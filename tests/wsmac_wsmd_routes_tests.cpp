// quinced's core route table on the ApiRouter (TD-01, TD-02, TD-19, TD-40, TD-47): auth, Host and
// Origin checks, JSON-only bodies and the UI file sandbox, on real objects that are constructed
// on a temp root and never started. The interop (P2), desktop (P3) and instances (P4) groups'
// checks are in wsmac_wsmd_routes_{interop,desktop,instances}_tests.cpp, built by their phase.
#include "wsm/api_router.hpp"
#include "wsm/app_installer.hpp"
#include "wsm/paths.hpp"
#include "wsm/process_identity.hpp"
#include "wsm/product.hpp"
#include "wsm/runtime_host.hpp"
#include "wsm/runtime_storage.hpp"
#include "wsm/drive_kind.hpp"
#include "wsm/ssh_port.hpp"
#include "wsm/storage_move.hpp"
#include "wsm/version.hpp"
#include "wsm/vm_paths.hpp"
#include "wsm/wsmd_routes.hpp"

#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <poll.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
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

// A command's stdout (test-only; the product never runs a shell).
static std::string capture(const std::string& command) {
    std::string out;
    if (FILE* f = popen(command.c_str(), "r")) {
        char buf[4096];
        for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) out.append(buf, n);
        pclose(f);
    }
    return out;
}

// A never-started guest link: guest_connected stays false.
static wsm::runtime::GuestLink idle_link() {
    return wsm::runtime::GuestLink([] { return std::optional<wsm::runtime::GuestSsh>(); },
                                   [](const wsm::runtime::GuestSsh&) { return 1; });
}

static int run(const std::filesystem::path& base, const std::filesystem::path& fake_reims) {
    namespace fs = std::filesystem;
    const fs::path root_path = base / "root";
    const std::string root = root_path.string();
    // HOME (and so ~/Quince-share) outside the data root: the root is a protected path.
    const fs::path home = base / "home";
    fs::create_directories(home / wsm::product::kShareName);
    setenv("HOME", home.c_str(), 1);
    setenv("XDG_CONFIG_HOME", (base / "config").c_str(), 1);
    setenv(wsm::product::kRootEnvVar, root.c_str(), 1);
    fs::create_directories(root_path);
    const fs::path ui = base / "ui";
    fs::create_directories(ui);
    std::ofstream(ui / "index.html") << "ok";
    std::ofstream(root_path / "secret.txt") << "outside";
    {   // L-220: the VP-exit check reads the log reims-ctl writes, <vm>/logs/qemu.log.
        const fs::path vm = root_path / "vm";
        fs::create_directories(vm / "logs");
        std::ofstream(vm / "logs" / "qemu.log") << "x: KVM: Unexpected VP exit code 4\n";
        CHECK(slurp(wsm::runtime::qemu_log_path(vm.string())).find("VP exit code 4") != std::string::npos);
    }
    const std::string ui_dir = ui.string();

    wsm::runtime::Provisioner provisioner(root);
    wsm::runtime::RuntimeHost runtime(root);
    wsm::runtime::AppRegistry apps((root_path / "runtime/config/apps.json").string());
    std::mutex apps_mu;
    auto link = idle_link();
    // The installer has its own link (connected), so the install checks can hold it busy at ssh.
    wsm::runtime::GuestLink install_link([] { return std::optional<wsm::runtime::GuestSsh>(wsm::runtime::GuestSsh{}); },
                                         [](const wsm::runtime::GuestSsh&) { return 0; }, 10ms);
    std::atomic<bool> ssh_hold{false}, ssh_entered{false};
    wsm::runtime::AppInstaller installer(root, runtime, install_link, [&]() -> std::optional<wsm::runtime::GuestSsh> {
        ssh_entered = true;
        while (ssh_hold) std::this_thread::sleep_for(5ms);
        return std::nullopt;   // "didn't respond": the job ends there
    }, apps, apps_mu);
    wsm::runtime::WebDavServer share(wsm::core::webdav_port(), std::string(32, 'a'));
    const std::string share_off_file = root + "/runtime/config/share-off";
    std::atomic<int64_t> cli_keepalive_ms{0};
    wsm::runtime::JobRunner jobs;
    bool auto_start_fake_called = false;
    std::vector<bool> startup_set;
    wsm::runtime::WsmdContext ctx{root, ui_dir, provisioner, runtime, share, link, share_off_file, cli_keepalive_ms, jobs,
                                  apps, apps_mu, installer,
                                  {},
                                  [&](bool on) { startup_set.push_back(on); return true; },
                                  [&] { auto_start_fake_called = true; return true; },
                                  [] { return std::vector<uint16_t>{3000, 5173}; }};

    const std::string token(64, 'f');
    const std::string host = "127.0.0.1:" + std::to_string(wsm::product::kApiPort);
    wsm::http::ApiRouter router(token, wsm::core::api_port());
    wsm::runtime::register_wsmd_routes(router, ctx);
    // Stand-in for peer_is_guest (H5): a request to 10.0.2.2 counts as the guest's here.
    router.set_guest_detector([](const wsm::http::HttpRequest& q) { return q.header("host").rfind("10.0.2.2:", 0) == 0; });
    const Headers H = {{"host", host}, {"authorization", "Bearer " + token}};
    const Headers json_ct = {{"content-type", "application/json"}};
    const Headers text_ct = {{"content-type", "text/plain"}};
    {   // L-118: a new data root has no storage folder yet; free space comes from its nearest parent.
        CHECK(!fs::exists(wsm::runtime::runtime_storage_path(root_path)));
        const auto fresh = nlohmann::json::parse(router.dispatch(req("GET", "/api/setup/plan", H)).body);
        CHECK(fresh.at("free_bytes").get<uint64_t>() > 0);
        // K5 (round 6 C3): one GPU key, graphics, with reims-ctl's values; no reims_metal.
        CHECK(fresh.at("graphics") == "reims-vgpu" && !fresh.contains("reims_metal"));
        CHECK(fresh.contains("kvm_ready") && !fresh.contains("whpx_ready"));
    }
    // A qemu.pid naming this process counts as a running QEMU once Quince's QEMU path is this binary.
    const fs::path qemu = wsm::runtime::runtime_qemu_executable(root_path);
    fs::create_directories(qemu.parent_path());
    fs::create_symlink(fs::read_symlink("/proc/self/exe"), qemu);

    auto home_page = router.dispatch(req("GET", "/", {{"host", host}}));
    CHECK(home_page.status == 200 && home_page.body == "ok");
    CHECK(router.dispatch(req("GET", "/api/health", {{"host", host}})).status == 401);                          // AC: no token
    CHECK(router.dispatch(req("GET", "/api/settings/ssh", {{"host", host}})).status == 401 && router.dispatch(req("POST", "/api/settings/ssh", {{"host", host}}, "{}")).status == 401);
    CHECK(router.dispatch(req("GET", "/api/health", {{"host", host}, {"origin", "https://evil.example"}, {"authorization", "Bearer " + token}})).status == 403);  // AC: other origin
    CHECK(router.dispatch(req("GET", "/api/health", {{"host", "10.0.2.2:" + std::to_string(wsm::product::kApiPort)}, {"authorization", "Bearer " + token}})).status == 403);  // guest
    {   // alpha integration: no settings or resource route is guest-reachable (the desktop and
        // instances groups' settings routes are checked in their own test files).
        const Headers guest = {{"host", "10.0.2.2:" + std::to_string(wsm::product::kApiPort)},
                               {"authorization", "Bearer " + token}, {"content-type", "application/json"}};
        for (const char* p : {"/api/settings/wsmacconfig", "/api/settings/file-access",
                              "/api/settings/auto-start",
                              "/api/settings/idle-shutdown", "/api/settings/resources", "/api/settings/gpu", "/api/settings/ssh"})
            CHECK(router.dispatch(req("GET", p, guest)).status == 403);
        for (const char* p : {"/api/settings/wsmacconfig", "/api/settings/wsmacconfig/open",
                              "/api/settings/file-access/open", "/api/settings/auto-start",
                              "/api/settings/idle-shutdown", "/api/settings/resources",
                              "/api/settings/gpu", "/api/settings/ssh"})
            CHECK(router.dispatch(req("POST", p, guest, "{}")).status == 403);
    }
    auto h = router.dispatch(req("GET", "/api/health", H));
    CHECK(h.status == 200 && nlohmann::json::parse(h.body)["status"] == "ok");
    for (const auto& [name, value] : h.headers) CHECK(name.find("Access-Control") == std::string::npos);
    CHECK(router.dispatch(req("POST", "/api/settings/auto-start", with(H, text_ct), "true")).status == 415);         // text body
    CHECK(router.dispatch(req("POST", "/api/settings/auto-start", with(H, json_ct), R"({"enabled":"yes"})")).status == 400);
    CHECK(router.dispatch(req("POST", "/api/settings/auto-start", with(H, json_ct), R"({})")).status == 400);
    {   // The unit's enabled state is the setting: the fakes are the only path (no systemctl here).
        auto as = router.dispatch(req("GET", "/api/settings/auto-start", H));
        CHECK(as.status == 200 && auto_start_fake_called && nlohmann::json::parse(as.body).at("enabled") == true);
        CHECK(router.dispatch(req("POST", "/api/settings/auto-start", with(H, json_ct), R"({"enabled":false})")).status == 200);
        CHECK(startup_set == std::vector<bool>{false});
        CHECK(!fs::exists(root_path / "runtime/config/auto-start"));
        // G1: the reply says when it applies (Settings map: now); the fake gets exactly the bool sent.
        auto on = router.dispatch(req("POST", "/api/settings/auto-start", with(H, json_ct), R"({"enabled":true})"));
        CHECK(on.status == 200 && nlohmann::json::parse(on.body).at("applies") == "now");
        CHECK((startup_set == std::vector<bool>{false, true}));
        CHECK(router.dispatch(req("POST", "/api/settings/auto-start", with(H, json_ct), R"({"enabled":1})")).status == 400);
        CHECK(startup_set.size() == 2);
        // Free memory when idle: a bool too, applied now.
        CHECK(router.dispatch(req("POST", "/api/settings/idle-shutdown", with(H, json_ct), R"({"enabled":"yes"})")).status == 400);
        auto idle = router.dispatch(req("POST", "/api/settings/idle-shutdown", with(H, json_ct), R"({"enabled":true})"));
        CHECK(idle.status == 200 && nlohmann::json::parse(idle.body).at("applies") == "now");
        CHECK(nlohmann::json::parse(router.dispatch(req("GET", "/api/settings/idle-shutdown", H)).body).at("enabled") == true);
        CHECK(router.dispatch(req("POST", "/api/settings/idle-shutdown", with(H, json_ct), R"({"enabled":false})")).status == 200);
    }
    CHECK(router.dispatch(req("GET", "/api/apps/icon?id=%zz", H)).status == 400);                               // TD-02 regression
    CHECK(router.dispatch(req("GET", "/ui/..%2Findex.html", {{"host", host}})).status == 404);
    CHECK(router.dispatch(req("GET", "/ui/..%2F..%2F..%2Fsecret.txt", {{"host", host}})).status == 404);
    CHECK(router.dispatch(req("GET", "/ui/%2Fetc%2Fpasswd", {{"host", host}})).status == 404);                  // TD-47, Linux form
    CHECK(router.dispatch(req("GET", "/ui/index.html%00.png", {{"host", host}})).status == 404);                // NUL
    CHECK(router.dispatch(req("GET", "/ui/sub%5C..%5Cindex.html", {{"host", host}})).status == 404);           // backslash
    fs::create_symlink(root_path / "secret.txt", ui / "link.txt");
    CHECK(router.dispatch(req("GET", "/ui/link.txt", {{"host", host}})).status == 404);                         // canonical containment
    auto ui_file = router.dispatch(req("GET", "/ui/index.html", {{"host", host}}));
    CHECK(ui_file.status == 200 && ui_file.body == "ok");
    // Groups of later phases are not built in P1.
    CHECK(router.dispatch(req("POST", "/api/apps/launch", with(H, json_ct), R"({"id":"x"})")).status == 404);   // P3 group not built
    CHECK(router.dispatch(req("POST", "/api/interop/exec", with(H, json_ct), "{}")).status == 404);            // P2 group not built
    CHECK(router.dispatch(req("POST", "/api/settings/ports", with(H, json_ct), "{}")).status == 404);          // P3 (beta.1 import)
    CHECK(router.dispatch(req("POST", "/api/keychain/import", with(H, json_ct), "{}")).status == 404);         // P2 (beta.1 import)
    CHECK(router.dispatch(req("GET", "/api/instances", H)).status != 404);                                      // P4 R1: built
    {   // Auto-update (0.3.0): the check through a fake fetch (no network), the status, and the install job
        // through a fake updater (no AppImage runs).
        int fetches = 0, fetch_rc = 0;
        std::string fetch_body, fetched_url;
        ctx.fetch = [&](const std::string& url, std::string* body) { ++fetches; fetched_url = url; *body = fetch_body; return fetch_rc; };
        // The fake AppRun: `--version <v>` stages (ready -> v), `--apply` drops the stage; on_stage / on_apply run inside.
        std::mutex up_mu;
        std::vector<std::vector<std::string>> updater;
        int stage_rc = 0, apply_rc = 0;
        std::function<void()> on_stage, on_apply;
        ctx.run_updater = [&](const std::vector<std::string>& a) {
            { std::lock_guard<std::mutex> l(up_mu); updater.push_back(a); }
            const fs::path u = base / "app" / ".update";
            if (a.size() == 2 && a[0] == "--version") {
                if (on_stage) on_stage();
                if (stage_rc == 0) { fs::create_directories(u); fs::remove(u / "ready"); fs::create_symlink(a[1], u / "ready"); }
                return stage_rc;
            }
            if (on_apply) on_apply();
            fs::remove(u / "ready");   // AppRun's apply drops the link whether it applies or fails
            return apply_rc;
        };
        const auto runs = [&] { std::lock_guard<std::mutex> l(up_mu); return updater; };
        const fs::path app = base / "app";
        fs::create_directories(app);
        ctx.appimage = app / "Quince.AppImage";
        const auto release = [](const std::string& v, bool asc) {
            nlohmann::json assets = nlohmann::json::array({{{"name", "Quince-" + v + "-x86_64.AppImage"}}});
            if (asc) assets.push_back({{"name", "SHA256SUMS-" + v + ".txt.asc"}});
            return nlohmann::json::array({{{"tag_name", "v" + v}, {"draft", false}, {"prerelease", false}, {"assets", assets}}}).dump();
        };
        const auto status = [&] { return nlohmann::json::parse(router.dispatch(req("GET", "/api/update/status", H)).body); };
        const auto check = [&] { return nlohmann::json::parse(router.dispatch(req("POST", "/api/update/check", with(H, json_ct), "{}")).body); };
        const auto install = [&] { return router.dispatch(req("POST", "/api/update/install", with(H, json_ct), "{}")); };
        const auto wait_job = [&](const wsm::http::HttpResponse& r) {
            const auto id = nlohmann::json::parse(r.body).at("job").get<uint64_t>();
            nlohmann::json t;
            for (int i = 0; i < 100; ++i) {
                t = nlohmann::json::parse(router.dispatch(req("GET", "/api/jobs?id=" + std::to_string(id), H)).body);
                if (t.at("state") != "running") break;
                std::this_thread::sleep_for(50ms);
            }
            return t;
        };
        // Nothing checked yet: nothing available, nothing to install, nothing sent.
        auto s = status();
        CHECK(s.at("available") == false && s.at("staged") == false && s.at("current") == wsm::kWsmVersion && fetches == 0);
        CHECK(install().status == 409 && runs().empty());
        // available_signed_installs: a job runs the AppRun verb with the version, built from nothing but the version.
        fetch_body = release("99.0.0", true);
        s = check();
        CHECK(fetches == 1 && fetched_url == "https://api.github.com/repos/xzZero/Quince/releases");
        CHECK(s.at("available") == true && s.at("latest") == "99.0.0" && s.at("is_signed") == true && s.at("error").is_null());
        CHECK(s.at("page_url") == "https://github.com/xzZero/Quince/releases/tag/v99.0.0" && s.at("last_check").get<int64_t>() > 0);
        CHECK(status() == s && fetches == 1);   // GET never fetches
        CHECK(fs::exists(root_path / "update.json"));
        const auto pid_file = runtime.current().vm_dir() / "qemu.pid";
        const auto macos_runs = [&](bool on) {
            if (on) { fs::create_directories(pid_file.parent_path()); std::ofstream(pid_file) << getpid(); }
            else fs::remove(pid_file);
        };
        const auto start_error = [&] { std::string e; ctx.runtime.ensure_running(e); return e; };
        using wsm::runtime::ApplyResult;
        const auto stage_again = [&] { fs::create_directories(app / ".update"); fs::remove(app / ".update" / "ready"); fs::create_symlink("99.0.0", app / ".update" / "ready"); };
        // install_idle_applies: the job stages (--version), then quinced applies at once (--apply): nothing runs.
        // During the apply and after it, until quinced restarts, a macOS start is refused (C2).
        // N1: during the apply, setup (begin, repair) and every job route (serial or not) answer 409 too.
        std::string start_err_during_apply;
        int begin_during_apply = 0, repair_during_apply = 0, job_during_apply = 0;
        std::string begin_error, job_error;
        on_apply = [&] {
            start_err_during_apply = start_error();
            auto b = router.dispatch(req("POST", "/api/setup/begin", with(H, json_ct), R"({"license_accepted":true})"));
            begin_during_apply = b.status;
            begin_error = nlohmann::json::parse(b.body, nullptr, false).value("error", "");
            repair_during_apply = router.dispatch(req("POST", "/api/setup/repair", with(H, json_ct), "{}")).status;
            auto t = router.dispatch(req("POST", "/api/vm/terminate", with(H, json_ct), "{}"));   // a serial job
            job_during_apply = t.status;
            job_error = nlohmann::json::parse(t.body, nullptr, false).value("error", "");
        };
        auto in = install();
        CHECK(in.status == 202);
        auto job = wait_job(in);
        CHECK(job.at("state") == "done" && job.at("result").at("ok") == true && job.at("result").at("applied") == true &&
              job.at("result").at("staged") == false);
        CHECK(runs() == (std::vector<std::vector<std::string>>{{"--version", "99.0.0"}, {"--apply"}}));
        CHECK(start_err_during_apply.find("Quince is updating") != std::string::npos);
        CHECK(begin_during_apply == 409 && begin_error == "Quince is updating, try again in a minute." && !provisioner.busy());
        CHECK(repair_during_apply == 409 && job_during_apply == 409 && job_error == "Quince is updating, try again in a minute.");
        CHECK(start_error().find("Quince is updating") != std::string::npos);
        auto vm_start = router.dispatch(req("POST", "/api/vm/start", with(H, json_ct), "{}"));
        CHECK(vm_start.status == 409 && nlohmann::json::parse(vm_start.body).at("error") == "Quince is updating, try again in a minute.");
        // R1: after the apply (until quinced restarts) the storage move and the disk resize are refused too.
        for (const auto& [path, body] : std::vector<std::pair<std::string, std::string>>{
                 {"/api/settings/storage/move", R"({"destination":"/nonexistent-dest"})"},
                 {"/api/settings/storage/move/resume", "{}"}, {"/api/settings/storage/move/rollback", "{}"},
                 {"/api/settings/storage/cleanup", "{}"}, {"/api/settings/disk", R"({"size_gib":200})"}}) {
            auto rr = router.dispatch(req("POST", path, with(H, json_ct), body));
            CHECK(rr.status == 409 && nlohmann::json::parse(rr.body, nullptr, false).value("error", "") == "Quince is updating, try again in a minute.");
        }
        ctx.runtime.block_starts("");   // the test's quinced is not restarted
        on_apply = nullptr;
        // macos_starts_during_download: the stage completes, but macOS now runs: no apply, "staged" (C2).
        on_stage = [&] { macos_runs(true); };
        job = wait_job(install());
        on_stage = nullptr;
        CHECK(job.at("result").at("ok") == true && job.at("result").at("staged") == true && job.at("result").at("applied") == false);
        CHECK(runs().back() == (std::vector<std::string>{"--version", "99.0.0"}));
        CHECK(status().at("staged") == true);
        CHECK(wsm::runtime::apply_staged_update(ctx) == ApplyResult::Held && runs().back().at(0) == "--version");   // still runs
        // N4: while macOS runs, a held start check never refuses: it is already running.
        {
            const auto toml = runtime.current().vm_dir() / "vm.toml";   // an installed runtime, so its QEMU counts as up
            const bool had = fs::exists(toml);
            if (!had) std::ofstream(toml) << "";
            ctx.runtime.block_starts("Quince is updating, try again in a minute.");
            std::string e;
            const bool ok = ctx.runtime.ensure_running(e);
            CHECK(ok && e.find("Quince is updating") == std::string::npos);
            ctx.runtime.block_starts("");
            if (!had) fs::remove(toml);
        }
        macos_runs(false);
        CHECK(start_error().find("Quince is updating") == std::string::npos);   // a refused apply lifts the block
        // apply_refused_while_a_job_runs: another job (an install, a storage move...) holds the apply off.
        std::atomic<bool> hold{true};
        const auto other = ctx.jobs.start("other", [&] { while (hold) std::this_thread::sleep_for(5ms); return nlohmann::json{{"ok", true}}; });
        CHECK(other != 0 && wsm::runtime::apply_staged_update(ctx) == ApplyResult::Held && runs().back().at(0) == "--version");
        hold = false;
        for (int i = 0; i < 100 && ctx.jobs.running("other"); ++i) std::this_thread::sleep_for(10ms);
        // N1: a serial job (storage move, disk resize, an instance job) holds it off as well.
        hold = true;
        const auto serial = ctx.jobs.start("other-serial", [&] { while (hold) std::this_thread::sleep_for(5ms); return nlohmann::json{{"ok", true}}; }, true);
        CHECK(serial != 0 && wsm::runtime::apply_staged_update(ctx) == ApplyResult::Held && runs().back().at(0) == "--version");
        hold = false;
        for (int i = 0; i < 100 && ctx.jobs.running("other-serial"); ++i) std::this_thread::sleep_for(10ms);
        // a failed apply lifts the block and says so; then a good one applies the staged version.
        apply_rc = 1;
        CHECK(wsm::runtime::apply_staged_update(ctx) == ApplyResult::Failed && runs().back() == std::vector<std::string>{"--apply"});
        CHECK(start_error().find("Quince is updating") == std::string::npos);
        apply_rc = 0;
        stage_again();
        CHECK(wsm::runtime::apply_staged_update(ctx) == ApplyResult::Applied && runs().back() == std::vector<std::string>{"--apply"});
        ctx.runtime.block_starts("");
        CHECK(status().at("staged") == false && wsm::runtime::apply_staged_update(ctx) == ApplyResult::None);   // nothing staged: nothing run
        fs::create_directories(app / ".update");
        fs::create_symlink("../../x", app / ".update" / "ready");
        auto n = runs().size();
        CHECK(wsm::runtime::apply_staged_update(ctx) == ApplyResult::None && runs().size() == n);   // never a path from the link
        fs::remove(app / ".update" / "ready");
        // one_update_at_a_time (C1): a second install while the first job runs answers 409.
        std::atomic<bool> stage_hold{true};
        on_stage = [&] { while (stage_hold) std::this_thread::sleep_for(5ms); };
        auto first = install();
        CHECK(first.status == 202);
        for (int i = 0; i < 100 && !ctx.jobs.running("update"); ++i) std::this_thread::sleep_for(5ms);
        auto second = install();
        CHECK(second.status == 409 && nlohmann::json::parse(second.body).at("error") == "An update is already running.");
        stage_hold = false;
        job = wait_job(first);
        on_stage = nullptr;
        ctx.runtime.block_starts("");
        // N2: the stage verified but --apply failed: a failure, and no stage left to promise.
        apply_rc = 1;
        job = wait_job(install());
        CHECK(job.at("result").at("ok") == false && job.at("result").at("staged") == false &&
              job.at("result").at("error").get<std::string>().find("couldn't be put in place") != std::string::npos);
        CHECK(start_error().find("Quince is updating") == std::string::npos);
        apply_rc = 0;
        // a failed stage: nothing applied
        stage_rc = 1;
        n = runs().size();
        job = wait_job(install());
        CHECK(job.at("result").at("ok") == false && !job.at("result").at("error").get<std::string>().empty() && runs().size() == n + 1);
        stage_rc = 0;
        fs::remove_all(app / ".update");
        // unsigned_refused: shown, never installed.
        fetch_body = release("99.0.1", false);
        s = check();
        CHECK(s.at("available") == true && s.at("latest") == "99.0.1" && s.at("is_signed") == false);
        n = runs().size();
        CHECK(install().status == 409 && runs().size() == n);
        // fetch_fails_keeps_last: no network, a timeout, or GitHub's 403 (curl -f exits 22): "error", the last good result kept.
        for (const auto& [rc, body] : std::vector<std::pair<int, std::string>>{{6, ""}, {28, ""}, {22, ""},
                                                                                 {0, R"({"message":"API rate limit exceeded"})"}, {0, "<html>"}}) {
            fetch_rc = rc;
            fetch_body = body;
            s = check();
            CHECK(s.at("error").is_string() && !s.at("error").get<std::string>().empty());
            CHECK(s.at("latest") == "99.0.1" && s.at("available") == true);
        }
        fetch_rc = 0;
        // same_or_older_never_available: a pulled release leaves only the running version.
        fetch_body = release(wsm::kWsmVersion, true);
        s = check();
        CHECK(s.at("available") == false && s.at("error").is_null() && install().status == 409);
        // daily: a check within 24 h without force sends nothing; an old last_check sends one.
        int before = fetches;
        wsm::runtime::check_for_update(ctx, false);
        CHECK(fetches == before);
        auto state = nlohmann::json::parse(slurp(root_path / "update.json"));
        state["last_check"] = state["last_check"].get<int64_t>() - 25 * 3600;
        std::ofstream(root_path / "update.json") << state.dump();
        wsm::runtime::check_for_update(ctx, false);
        CHECK(fetches == before + 1);
        // check_off: no automatic check (the timer sends nothing); an explicit check (POST, quince --update) still asks.
        const fs::path conf = base / "config" / "quince" / "quince.conf";
        fs::create_directories(conf.parent_path());
        const std::string conf_before = fs::exists(conf) ? slurp(conf) : std::string();
        std::ofstream(conf, std::ios::app) << "\n[update]\ncheck = off\n";
        before = fetches;
        state["last_check"] = 0;
        std::ofstream(root_path / "update.json") << state.dump();
        wsm::runtime::check_for_update(ctx, false);
        CHECK(fetches == before);
        s = check();
        CHECK(fetches == before + 1 && s.at("error").is_null() && s.at("available") == false);
        std::ofstream(conf) << conf_before;
        // A damaged state file is a fresh start, not a crash.
        std::ofstream(root_path / "update.json") << "{not json";
        CHECK(status().at("available") == false);
        // Guest-unreachable like every settings route.
        const Headers guest = {{"host", "10.0.2.2:" + std::to_string(wsm::product::kApiPort)}, {"authorization", "Bearer " + token}, {"content-type", "application/json"}};
        CHECK(router.dispatch(req("GET", "/api/update/status", guest)).status == 403);
        CHECK(router.dispatch(req("POST", "/api/update/install", guest, "{}")).status == 403);
        ctx.fetch = nullptr;
        ctx.run_updater = nullptr;
    }
    CHECK(router.dispatch(req("GET", "/api/apps", H)).status == 200);                                           // A6 library route is core
    CHECK(router.dispatch(req("POST", "/api/setup/repair", with(H, json_ct), R"({"ssh_port":70000})")).status == 400);
    auto term = router.dispatch(req("POST", "/api/vm/terminate", with(H, json_ct), "{}"));     // P2 A2: hard stop
    CHECK(term.status == 202);                                                                   // a vm-terminate job (P1 C3)
    {   // Let it end, so the vm/start job below is not joined to it.
        const auto id = nlohmann::json::parse(term.body).at("job").get<uint64_t>();
        nlohmann::json t;
        for (int i = 0; i < 100; ++i) {
            t = nlohmann::json::parse(router.dispatch(req("GET", "/api/jobs?id=" + std::to_string(id), H)).body);
            if (t.at("state") != "running") break;
            std::this_thread::sleep_for(100ms);
        }
        CHECK(t.at("state") == "done" && t.at("result").contains("ok"));
    }
    CHECK(router.dispatch(req("POST", "/api/vm/terminate", {{"host", host}, {"content-type", "application/json"}}, "{}")).status == 401);
    auto fw = router.dispatch(req("GET", "/api/forwards", H));                                   // P2 E2
    CHECK(fw.status == 200 && nlohmann::json::parse(fw.body)["ports"] == nlohmann::json({3000, 5173}));
    ctx.forwarded_ports = nullptr;
    fw = router.dispatch(req("GET", "/api/forwards", H));                                        // default until P2 E2
    CHECK(fw.status == 200 && nlohmann::json::parse(fw.body)["ports"].is_array() && nlohmann::json::parse(fw.body)["ports"].empty());
    auto ka = router.dispatch(req("POST", "/api/vm/keepalive", with(H, json_ct), "{}"));      // P2 B3
    CHECK(ka.status == 200 && nlohmann::json::parse(ka.body)["ok"] == true && cli_keepalive_ms.load() > 0);
    auto vs = router.dispatch(req("GET", "/api/vm/status", H));
    CHECK(vs.status == 200 && nlohmann::json::parse(vs.body)["ssh_port"] == wsm::product::kSshDefaultPort);
    CHECK(nlohmann::json::parse(vs.body)["macos_name"] == "macOS Tahoe");   // L-313: no record runs Tahoe
    CHECK(nlohmann::json::parse(vs.body).at("graphics") == "reims-vgpu" && !nlohmann::json::parse(vs.body).contains("reims_metal"));   // K5
    {
        auto j = nlohmann::json::parse(vs.body);
        // P3 W7: open_windows and display are back (0 and false without the desktop group); no compositor_gpu.
        CHECK(vs.status == 200 && j["guest_connected"] == false && j["open_windows"] == 0 && j["display"] == false && !j.contains("compositor_gpu"));
    }
    // Share policy (owner, 2026-12-07): one shared folder by default, no whole filesystem.
    auto shares = router.dispatch(req("GET", "/api/shares", H));
    CHECK(shares.status == 200);
    const auto share_list = nlohmann::json::parse(shares.body);
    CHECK(share_list.at("shares").size() == 1 && share_list.at("shares")[0].at("mode") == "rw" &&
          share_list.at("shares")[0].at("path") == share_list.at("default") && share_list.at("shares")[0].at("drive") == false);
    CHECK(!share_list.contains("drives"));   // no drive letters on Linux (E1)
    fs::create_directories(base / "shared here");
    fs::create_directories(base / "read only");
    const nlohmann::json opt_in = {{"shares", {{{"path", (base / "shared here").string()}, {"mode", "rw"}},
                                               {{"path", (base / "read only").string()}, {"mode", "ro"}}}}};
    int remounts = 0;
    ctx.remount_share = [&] { ++remounts; };
    auto saved = router.dispatch(req("POST", "/api/shares", with(H, json_ct), opt_in.dump()));
    CHECK(saved.status == 200 && remounts == 1);
    const auto saved_list = nlohmann::json::parse(saved.body).at("shares");
    CHECK(saved_list.size() == 2 && saved_list[1].at("path") == (base / "read only").string() && saved_list[1].at("mode") == "ro" &&
          saved_list[1].at("drive") == false && saved_list[0].at("name") == "shared here");
    const auto bad_share = [&](const std::string& body) {
        return router.dispatch(req("POST", "/api/shares", with(H, json_ct), body)).status == 400;
    };
    CHECK(bad_share(R"({"shares":[{"path":"relative/dir","mode":"rw"}]})"));
    CHECK(bad_share(R"({"shares":[{"path":"/","mode":"ro"}]})"));                                        // the whole filesystem
    CHECK(bad_share(nlohmann::json{{"shares", {{{"path", (base / "read only").string()}, {"mode", "maybe"}}}}}.dump()));
    CHECK(bad_share(R"({"shares":[{"path":"/no such folder 7f3a","mode":"ro"}]})"));                    // missing
    CHECK(bad_share(R"({"shares":"/"})"));
    CHECK(router.dispatch(req("GET", "/api/shares", H)).body == saved.body);                            // unchanged
    CHECK(remounts == 1);
    {   // G1 (spec 9, P1 share policy): $HOME only by explicit opt-in, with the write warning; a
        // folder inside ~/.ssh is refused with the policy's reason; nothing is saved on a refusal.
        const auto with_list = [&](nlohmann::json list, bool confirm) {
            nlohmann::json body{{"shares", list}};
            if (confirm) body["confirm_home"] = true;
            return router.dispatch(req("POST", "/api/shares", with(H, json_ct), body.dump()));
        };
        nlohmann::json list = opt_in.at("shares");
        list.push_back({{"path", home.string()}, {"mode", "rw"}});
        auto ask = with_list(list, false);
        CHECK(ask.status == 409 && nlohmann::json::parse(ask.body).at("needs_confirm") == true);
        CHECK(router.dispatch(req("GET", "/api/shares", H)).body == saved.body && remounts == 1);
        auto yes = with_list(list, true);
        const auto yj = nlohmann::json::parse(yes.body);
        CHECK(yes.status == 200 && yj.at("warning").get<std::string>().find("home folder") != std::string::npos && remounts == 2);
        CHECK(yj.at("shares").size() == 3 && yj.at("shares")[2].at("warn_write") == true);
        auto again = with_list(list, false);   // already shared: no second question
        CHECK(again.status == 200 && !nlohmann::json::parse(again.body).contains("warning"));
        fs::create_directories(home / ".ssh" / "keys");
        nlohmann::json ssh = opt_in.at("shares");
        ssh.push_back({{"path", (home / ".ssh" / "keys").string()}, {"mode", "ro"}});
        auto refused = with_list(ssh, true);
        CHECK(refused.status == 400 && nlohmann::json::parse(refused.body).at("error").get<std::string>().find("keys or settings") != std::string::npos);
        CHECK(with_list(opt_in.at("shares"), false).status == 200);   // home not shared again
        {   // Review I1: "Add folder…" goes through the same gate. The route is a job, so the 409 is its result.
            std::string picked = home.string();
            ctx.pick_folder = [&picked] { return picked; };
            const auto add = [&](const std::string& body) {
                auto started = router.dispatch(req("POST", "/api/shares/add-folder", with(H, json_ct), body));
                if (started.status != 202) return nlohmann::json{{"ok", "not a job"}};
                const auto id = nlohmann::json::parse(started.body).at("job").get<uint64_t>();
                nlohmann::json t;
                for (int i = 0; i < 100; ++i) {
                    t = nlohmann::json::parse(router.dispatch(req("GET", "/api/jobs?id=" + std::to_string(id), H)).body);
                    if (t.at("state") != "running") break;
                    std::this_thread::sleep_for(20ms);
                }
                return t.at("result");
            };
            const int before = remounts;
            auto asked = add("{}");
            CHECK(asked.at("ok") == false && asked.at("needs_confirm") == true && asked.at("path") == home.string());
            CHECK(router.dispatch(req("GET", "/api/shares", H)).body == saved.body && remounts == before);   // nothing saved
            auto confirmed = add(R"({"confirm_home":true})");
            CHECK(confirmed.at("ok") == true && confirmed.at("warning").get<std::string>().find("home folder") != std::string::npos);
            CHECK(confirmed.at("shares").back().at("path") == home.string() && confirmed.at("shares").back().at("mode") == "ro");
            picked = (home / ".ssh" / "keys").string();   // M7: the policy's reason, as POST /api/shares gives it
            auto refused_pick = add("{}");
            CHECK(refused_pick.at("ok") == false && refused_pick.at("error").get<std::string>().find("keys or settings") != std::string::npos);
            std::ofstream(home / "a-file.txt") << "x";   // final review: a picked file (or a gone folder) is not a share
            for (const auto& p : {home / "a-file.txt", home / "gone"}) {
                picked = p.string();
                auto not_dir = add("{}");
                CHECK(not_dir.at("ok") == false && not_dir.at("error") == "Choose an existing folder on this computer.");
            }
            fs::remove(home / "a-file.txt");
            ctx.pick_folder = nullptr;
            CHECK(with_list(opt_in.at("shares"), false).status == 200);   // back to the list above
        }
        CHECK(router.dispatch(req("GET", "/api/shares", H)).body == saved.body);
        remounts = 1;
    }
    auto share_off = router.dispatch(req("POST", "/api/share", with(H, json_ct), R"({"enabled":false})"));
    CHECK(share_off.status == 200 && remounts == 2 && fs::exists(share_off_file) && !share.enabled());
    CHECK(router.dispatch(req("POST", "/api/share", with(H, json_ct), R"({"enabled":true})")).status == 200 && !fs::exists(share_off_file));
    ctx.remount_share = nullptr;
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
        std::this_thread::sleep_for(100ms);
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
        std::this_thread::sleep_for(100ms);
    CHECK(nlohmann::json::parse(router.dispatch(req("GET", "/api/vm/status", H)).body).at("state") != "stopping");
    CHECK(router.dispatch(req("POST", "/api/setup/begin", with(H, json_ct), R"({"license_accepted":false})")).status == 400);

    {   // P3 I3 second_instance_refused_while_running: one macOS at a time, whichever instance runs.
        const auto vms = root_path / "runtime" / "reims-ctl" / "vms";
        for (const char* n : {wsm::product::kVmName, "sonoma"}) {
            fs::create_directories(vms / n);
            std::ofstream(vms / n / "vm.toml") << "name = \"" << n << "\"\ncpus = 2\nmemory_mib = 4096\n[network]\nssh_port = 53299\n";
        }
        const auto pid_file = vms / wsm::product::kVmName / "qemu.pid";
        std::ofstream(pid_file) << getpid();   // a live process stands in for its QEMU
        const auto sonoma = *wsm::runtime::vm_paths(root_path, "sonoma");
        CHECK(wsm::runtime::running_instance(root_path) == std::optional<std::string>(wsm::product::kVmName));
        std::string err;
        CHECK(!runtime.select(sonoma, err) && err == "Stop quince-default first: only one macOS runs at a time.");
        CHECK(!provisioner.select(sonoma, err) && err == "Stop quince-default first: only one macOS runs at a time.");
        CHECK(runtime.current().name == wsm::product::kVmName && provisioner.current().name == wsm::product::kVmName);
        fs::remove(pid_file);
        CHECK(!wsm::runtime::running_instance(root_path));
        CHECK(runtime.select(sonoma, err) && provisioner.select(sonoma, err));
        fs::create_directories(sonoma.config_dir());
        std::ofstream(sonoma.config_dir() / "macos") << "sonoma";   // as setup records it (H1)
        auto vs2 = nlohmann::json::parse(router.dispatch(req("GET", "/api/vm/status", H)).body);
        CHECK(vs2.at("instance") == "sonoma" && vs2.at("ssh_port") == 53299 && vs2.at("vcpus") == 2);
        CHECK(vs2.at("macos_name") == "macOS Sonoma");   // L-313: the Manager's label
        CHECK(vs2.at("graphics") == "vmware-svga");      // K5: Sonoma runs the fallback display
        CHECK(vs2.at("macos") == "sonoma" && vs2.at("macos_version") == 14);   // B1: the same keys as an /api/instances item
        std::ofstream(sonoma.config_dir() / "macos", std::ios::trunc) << "nosuch";
        CHECK(nlohmann::json::parse(router.dispatch(req("GET", "/api/vm/status", H)).body).at("macos_version") == 0);   // unknown slug
        std::ofstream(sonoma.config_dir() / "macos", std::ios::trunc) << "sonoma";
        CHECK(nlohmann::json::parse(router.dispatch(req("GET", "/api/setup/progress", H)).body).at("instance") == "sonoma");
        CHECK(router.dispatch(req("POST", "/api/setup/repair", with(H, json_ct), R"({"vm":"Bad_Name"})")).status == 400);
        // L-318: setup's manual key, click and frame routes drive the selected instance's QMP socket.
        const std::string sock = sonoma.qmp_sock().string();
        if (sock.size() >= sizeof(sockaddr_un{}.sun_path)) {
            std::cout << "temp path too long for AF_UNIX: L-318 check skipped\n";
        } else {
            fs::create_directories(sonoma.qmp_sock().parent_path());
            fs::remove(sock);
            const int listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
            sockaddr_un address{};
            address.sun_family = AF_UNIX;
            std::memcpy(address.sun_path, sock.c_str(), sock.size() + 1);
            CHECK(listener >= 0 && bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 &&
                  listen(listener, 4) == 0);
            std::atomic<int> served{0};
            std::atomic<bool> stop{false};
            std::thread server([&] {   // a QMP stand-in: a greeting, then {"return":{}} per command line
                while (!stop) {
                    pollfd p{listener, POLLIN, 0};
                    if (poll(&p, 1, 50) <= 0) continue;
                    const int c = accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
                    if (c < 0) continue;
                    ++served;
                    timeval timeout{3, 0};
                    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
                    if (send(c, "{\"QMP\":{}}\n", 11, MSG_NOSIGNAL) < 0) {}
                    char buf[4096];
                    for (ssize_t n; (n = recv(c, buf, sizeof(buf), 0)) > 0;)
                        for (ssize_t i = 0; i < n; ++i)
                            if (buf[i] == '\n' && send(c, "{\"return\":{}}\n", 14, MSG_NOSIGNAL) < 0) {}
                    close(c);
                }
            });
            const auto key = router.dispatch(req("POST", "/api/setup/key", with(H, json_ct), R"({"qcode":"ret"})"));
            const auto click = router.dispatch(req("POST", "/api/setup/click", with(H, json_ct), R"({"x":100,"y":100})"));
            router.dispatch(req("GET", "/api/setup/frame", H));   // no screen file from the stand-in: 503 is fine
            stop = true;
            server.join();
            close(listener);
            fs::remove(sock);
            CHECK(key.body == "{\"ok\":true}" && click.body == "{\"ok\":true}");
            CHECK(served == 3);
            // C2: the frame file is the guest's screen: 0600, made before QEMU writes it.
            struct stat fst{};
            CHECK(stat((root_path / "cache/tmp/wsm_setup_frame.ppm").c_str(), &fst) == 0 && (fst.st_mode & 0777) == 0600);
        }
    }
    {   // P3 B2: reims-ctl's version is checked; a mismatch is reported, a missing one blocks setup.
        CHECK(nlohmann::json::parse(router.dispatch(req("GET", "/api/health", H)).body).at("reims_ctl") == "unchecked");
        CHECK(runtime.check_reims_ctl() == wsm::runtime::ReimsVersion::Missing);
        auto missing = router.dispatch(req("POST", "/api/setup/begin", with(H, json_ct), R"({"license_accepted":true})"));
        CHECK(missing.status == 503 && nlohmann::json::parse(missing.body).at("error") == "Quince's reims-ctl is missing or broken. Repair the Quince installation.");
        fs::create_directories(root_path / "cache" / "cargo" / "bin");
        fs::copy_file(fake_reims, root_path / "cache" / "cargo" / "bin" / "reims-ctl");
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
        // C2: Quince's three licence sources; WSMac's CLI text is not one of them.
        CHECK(begin(R"({"license_accepted":true,"via":"wsmac --install --accept-license"})").status == 400);
        const auto pid_file = root_path / "runtime" / "reims-ctl" / "vms" / wsm::product::kVmName / "qemu.pid";
        std::ofstream(pid_file) << getpid();
        auto other = begin(R"({"license_accepted":true,"instance":"other"})");
        CHECK(other.status == 409 && error_of(other) == "Stop quince-default first: only one macOS runs at a time.");
        CHECK(runtime.current().name == "sonoma");   // a refused begin selects nothing
        fs::remove(pid_file);
        CHECK(begin(R"({"license_accepted":true,"instance":"other","via":"quince --install --accept-license"})").status == 200);
        const auto acceptance = nlohmann::json::parse(slurp(root_path / "runtime" / "config" / "license-acceptance.json"), nullptr, false);
        CHECK(acceptance.is_object() && acceptance.value("accepted_via", "") == "quince --install --accept-license");
        CHECK(acceptance.value("instance", "") == "other" && acceptance.value("macos", "") == "tahoe");
        CHECK(runtime.current().name == "other" && provisioner.current().name == "other");
        // The fake reims-ctl creates the VM, so setup would go on to boot it: cancel it and let it end.
        router.dispatch(req("POST", "/api/setup/cancel", with(H, json_ct), "{}"));
        for (int i = 0; i < 600 && provisioner.busy(); ++i) std::this_thread::sleep_for(100ms);
        CHECK(!provisioner.busy());
        // P3 V2: "allow_unsupported" lets a T2 run install a known version that is not supported yet
        // (none is left since V2 T2); unknown versions and a non-boolean flag stay refused.
        CHECK(begin(R"({"license_accepted":true,"instance":"other","macos":"ventura","allow_unsupported":true})").status == 400);
        CHECK(begin(R"({"license_accepted":true,"instance":"other","macos":"sonoma","allow_unsupported":"yes"})").status == 400);
        CHECK(begin(R"({"license_accepted":true,"instance":"other","macos":"sonoma","allow_unsupported":true,"via":"quinced API"})").status == 200);
        for (int i = 0; i < 600 && provisioner.busy(); ++i) std::this_thread::sleep_for(100ms);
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
        CHECK(plan.at("graphics") == "vmware-svga");   // K5: the chosen macOS's graphics
        CHECK(provisioner.select(*wsm::runtime::vm_paths(root_path, "other"), serr));
    }
    {   // /api/versions (from P3 L1's block; the instance checks moved to the instances test).
        const auto v = nlohmann::json::parse(router.dispatch(req("GET", "/api/versions", H)).body);
        CHECK(v.at("online") == false && v.at("versions").size() == 3);
        CHECK(v.at("versions")[0].at("slug") == "tahoe" && v.at("versions")[0].at("supported") == true);
        // K5: Tahoe runs reims Metal, the others the fallback display; graphics is the only GPU key.
        for (const auto& e : v.at("versions")) {
            CHECK(e.at("graphics") == (e.at("slug") == "tahoe" ? "reims-vgpu" : "vmware-svga"));
            CHECK(!e.contains("reims_metal") && !e.contains("gpu"));
        }
        CHECK(v.at("versions")[2].at("slug") == "sonoma" && v.at("versions")[2].at("graphics") == "vmware-svga");
        // CLI-only mode: [runtime] graphics = vmware-svga is what Tahoe runs too (graphics_for).
        const auto conf = wsm::runtime::wsmac_config_path();
        fs::create_directories(conf.parent_path());
        const bool had = fs::exists(conf);
        if (had) fs::rename(conf, fs::path(conf) += ".keep");
        std::ofstream(conf) << "[runtime]\ngraphics = vmware-svga\n";
        const auto cli = nlohmann::json::parse(router.dispatch(req("GET", "/api/versions", H)).body);
        fs::remove(conf);
        if (had) fs::rename(fs::path(conf) += ".keep", conf);
        CHECK(cli.at("versions")[0].at("slug") == "tahoe" && cli.at("versions")[0].at("graphics") == "vmware-svga");
    }
    {   // P3 R3: the GPU choice, from reims-ctl's list (the fake lists two); applied at the next start.
        auto post = [&](const std::string& body) { return router.dispatch(req("POST", "/api/settings/gpu", with(H, json_ct), body)); };
        auto get = router.dispatch(req("GET", "/api/settings/gpu", H));
        CHECK(get.status == 200);
        const auto g = nlohmann::json::parse(get.body);
        CHECK(g.at("selected") == "auto" && g.at("gpus").size() == 2);
        CHECK(g.at("gpus")[0].at("index") == 1 && g.at("gpus")[1].at("name") == "Intel(R) HD Graphics 630 (KBL GT2)");
        CHECK(post(R"({"gpu":"x"})").status == 400);
        CHECK(post(R"({"gpu":0})").status == 400);   // reims-ctl numbers GPUs from 1
        CHECK(post(R"({"gpu":3})").status == 400);   // not in the list
        CHECK(post(R"({"gpu":9})").status == 400);
        CHECK(post(R"({"gpu":"1"})").status == 400);   // an index is a number, not text
        auto chosen = post(R"({"gpu":"auto"})");   // G1: the reply says when it applies
        CHECK(chosen.status == 200 && nlohmann::json::parse(chosen.body).at("applies") == "next-start");
        const auto pid_file = runtime.current().vm_dir() / "qemu.pid";
        fs::create_directories(pid_file.parent_path());
        std::ofstream(pid_file) << getpid();
        auto running = post(R"({"gpu":2})");
        CHECK(running.status == 409);
        fs::remove(pid_file);
    }
    {   // P3 N3: Settings > SSH on a sandbox HOME (never the real ~/.ssh): the P2 Include block, the
        // port (next start) and the fingerprints; no key material in any answer.
        const fs::path ssh_config = home / ".ssh" / "config";
        const auto get = [&] { return router.dispatch(req("GET", "/api/settings/ssh", H)); };
        const auto post = [&](const std::string& body) { return router.dispatch(req("POST", "/api/settings/ssh", with(H, json_ct), body)); };
        const auto vm = runtime.current();
        fs::create_directories(vm.guest_dir());
        const fs::path key = vm.guest_dir() / "id_ed25519";
        fs::remove(key);
        fs::remove(key.string() + ".pub");
        const bool have_keygen = std::system(("/usr/bin/ssh-keygen -q -t ed25519 -N '' -C n3 -f '" + key.string() + "' >/dev/null 2>&1").c_str()) == 0;
        CHECK(have_keygen);
        if (have_keygen) std::ofstream(vm.guest_dir() / "known_hosts") << "quince-guest " << slurp(key.string() + ".pub");
        CHECK(slurp(key.string()).find("BEGIN OPENSSH PRIVATE KEY") != std::string::npos);
        const std::string original = "Host keep\n    User me\n";
        fs::create_directories(ssh_config.parent_path());
        std::ofstream(ssh_config) << original;
        auto g = get();
        CHECK(g.status == 200);
        auto gj = nlohmann::json::parse(g.body);
        CHECK(gj.at("enabled") == false && gj.at("command") == "ssh quince-guest");
        CHECK(gj.at("port") == wsm::runtime::runtime_ssh_port(root) && gj.at("key") == key.string());
        CHECK(gj.at("key_fingerprint").get<std::string>().rfind("SHA256:", 0) == 0);
        CHECK(gj.at("host_key_fingerprint").get<std::string>().rfind("SHA256:", 0) == 0);
        CHECK(g.body.find("PRIVATE KEY") == std::string::npos);
        CHECK(post(R"({"enabled":"yes"})").status == 400 && post("{}").status == 400);
        auto on = post(R"({"enabled":true})");
        CHECK(on.status == 200 && nlohmann::json::parse(on.body).at("applies") == "now");
        CHECK(slurp(ssh_config.string()).find("# >>> quince >>>") == 0 && slurp(ssh_config.string()).find(original) != std::string::npos);
        CHECK(nlohmann::json::parse(get().body).at("enabled") == true);
        CHECK(get().body.find("PRIVATE KEY") == std::string::npos);
        CHECK(post(R"({"enabled":false})").status == 200);
        CHECK(slurp(ssh_config.string()) == original);
        CHECK(nlohmann::json::parse(get().body).at("enabled") == false);
        {   // P8 C2: in an AppImage the ProxyCommand names the installed link, never the per-run mount.
            const fs::path image = home / "Quince.AppImage";
            std::ofstream(image) << "image";
            setenv("APPIMAGE", image.c_str(), 1);
            auto refused = post(R"({"enabled":true})");
            CHECK(refused.status == 409 && refused.body.find("install` first") != std::string::npos);
            CHECK(slurp(ssh_config.string()) == original);
            fs::create_directories(home / ".local/bin");
            fs::create_symlink(image, home / ".local/bin/quince");
            CHECK(post(R"({"enabled":true})").status == 200);
            CHECK(slurp((base / "config/quince/ssh_config").string()).find((home / ".local/bin/quince").string()) != std::string::npos);
            CHECK(post(R"({"enabled":false})").status == 200 && slurp(ssh_config.string()) == original);
            unsetenv("APPIMAGE");
            fs::remove(home / ".local/bin/quince");
        }
        // The port: Settings map 1024..65535, not Quince's own, not a ports.rules host port, free now.
        const fs::path calls = root_path / "cache" / "cargo" / "bin" / "calls.log";
        std::ofstream(calls).close();
        CHECK(post(R"({"port":80})").status == 400);
        CHECK(post(R"({"port":17621})").status == 400);
        CHECK(post(R"({"port":17622})").status == 400);
        CHECK(post(R"({"port":65536})").status == 400 && post(R"({"port":"2522"})").status == 400 && post(R"({"port":2522.5})").status == 400);
        {   // An ephemeral port, so it differs from the instance's own (which is never probed).
            const int s = socket(AF_INET, SOCK_STREAM, 0);
            sockaddr_in a{};
            socklen_t alen = sizeof a;
            a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            CHECK(bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0 && listen(s, 1) == 0 && getsockname(s, reinterpret_cast<sockaddr*>(&a), &alen) == 0);
            const int busy = ntohs(a.sin_port);
            CHECK(post("{\"port\":" + std::to_string(busy) + "}").status == 400);   // in use
            close(s);
        }
        {   // H1: another instance's vm.toml holds the port, so the bind probe (stopped) says free but it is refused.
            const fs::path other = root_path / "runtime" / "reims-ctl" / "vms" / "n3-other";
            fs::create_directories(other);
            std::ofstream(other / "vm.toml") << "name = \"n3-other\"\n[network]\nssh_port = 2533\n";
            CHECK(post(R"({"port":2533})").status == 400);
            fs::remove_all(other);
        }
        CHECK(slurp(calls.string()).empty());   // nothing was saved by a refusal
        auto set = post(R"({"port":2522})");
        CHECK(set.status == 200 && nlohmann::json::parse(set.body).at("applies") == "next-start");
        CHECK(slurp(calls.string()) == "set " + vm.name + " --ssh-port 2522\n");
        fs::remove(calls);
    }
    {   // G1 (Settings map): memory 4096 <= m <= host - 4096 MiB, cpus 2 <= c <= min(16, host); a bad
        // body is refused at once (400), before any job; a good one says when it applies.
        auto post = [&](const nlohmann::json& body) { return router.dispatch(req("POST", "/api/settings/resources", with(H, json_ct), body.dump())); };
        const auto error_of = [](const wsm::http::HttpResponse& r) { return nlohmann::json::parse(r.body).at("error").get<std::string>(); };
        const auto res = nlohmann::json::parse(router.dispatch(req("GET", "/api/settings/resources", H)).body);
        const auto host_mib = res.at("host_mib").get<long long>();
        const int cpus_ok = std::min(2, res.at("max_cpus").get<int>());
        CHECK(res.at("max_mib").get<long long>() == std::max(0LL, host_mib - 4096) / 1024 * 1024);   // review M2: the same cap as POST
        auto low = post({{"memory_mib", 2048}, {"cpus", 2}});
        CHECK(low.status == 400 && error_of(low).find("at least 4 GB") != std::string::npos);
        CHECK(post({{"memory_mib", host_mib - 4096 + 256}, {"cpus", 2}}).status == 400);
        CHECK(post({{"memory_mib", 4096}, {"cpus", 1}}).status == 400);
        CHECK(post({{"memory_mib", 4096}, {"cpus", 17}}).status == 400);
        CHECK(post({{"memory_mib", 4096}, {"cpus", 2.5}}).status == 400);
        CHECK(post({{"memory_mib", "4096"}, {"cpus", 2}}).status == 400);
        CHECK(post({{"memory_mib", 4096}, {"cpus", 2}, {"restart", "yes"}}).status == 400);
        if (host_mib >= 8192) {   // a host that can run macOS at all
            const fs::path toml = fs::path(runtime.vm_dir()) / "vm.toml";   // an installed runtime (reims-ctl is the fake)
            fs::create_directories(toml.parent_path());
            const bool had_toml = fs::exists(toml);
            if (!had_toml) std::ofstream(toml) << "";
            auto ok = post({{"memory_mib", 4096}, {"cpus", cpus_ok}});
            CHECK(ok.status == 202);
            const auto id = nlohmann::json::parse(ok.body).at("job").get<uint64_t>();
            nlohmann::json t;
            for (int i = 0; i < 100; ++i) {
                t = nlohmann::json::parse(router.dispatch(req("GET", "/api/jobs?id=" + std::to_string(id), H)).body);
                if (t.at("state") != "running") break;
                std::this_thread::sleep_for(50ms);
            }
            CHECK(t.at("state") == "done" && t.at("result").at("ok") == true && t.at("result").at("applies") == "next-start");
            if (!had_toml) fs::remove(toml);
        }
    }
    {   // UI: Open quince.conf opens exactly the user's file (never a path from the request), creates
        // it with a comment header when missing, and is not for the guest.
        const auto profile = base / "openprofile";
        fs::create_directories(profile);
        setenv("XDG_CONFIG_HOME", profile.c_str(), 1);
        const auto conf = profile / "quince" / "quince.conf";
        std::vector<fs::path> opened;
        ctx.open_file = [&](const fs::path& p) { opened.push_back(p); return true; };
        const auto open = [&](const Headers& hh, const std::string& body) {
            return router.dispatch(req("POST", "/api/settings/wsmacconfig/open", with(hh, json_ct), body)); };
        CHECK(open(H, R"({"path":"/etc/passwd"})").status == 200);
        CHECK(opened.size() == 1 && opened[0] == conf);
        std::string first;
        std::getline(std::ifstream(conf), first);
        CHECK(first.rfind("# ", 0) == 0);                                                                // created, with a header
        std::ofstream(conf, std::ios::binary | std::ios::trunc) << "# mine\n[network]\n";
        CHECK(open(H, "{}").status == 200 && opened.size() == 2);
        CHECK(slurp(conf) == "# mine\n[network]\n");                                                    // an existing file is not touched
        const Headers guest = {{"host", "10.0.2.2:" + std::to_string(wsm::product::kApiPort)}, {"authorization", "Bearer " + token}};
        CHECK(open(guest, "{}").status == 403 && opened.size() == 2);                                    // not guest-reachable
        CHECK(open({{"host", host}}, "{}").status == 401);                                               // needs the API token
        ctx.open_file = [](const fs::path&) { return false; };
        const auto failed = open(H, "{}");
        CHECK(failed.status == 500 && !nlohmann::json::parse(failed.body).at("error").get<std::string>().empty());
        ctx.open_file = nullptr;
        // The default handler needs a display; tests have none, so nothing is spawned.
        CHECK(open(H, "{}").status == 500);
    }
    {   // P6 U4: Show in folder shows only the report quinced saved last, never a path from the
        // request; before any report it says so. (The file manager window itself is T2.)
        const auto show = [&](const Headers& hh, const std::string& body) {
            return router.dispatch(req("POST", "/api/diagnostics/show", with(hh, json_ct), body)); };
        const auto none = show(H, R"({"path":"/etc/passwd"})");
        CHECK(none.status == 404 && nlohmann::json::parse(none.body).value("error", "") == "Save a diagnostic report first.");
        const Headers guest = {{"host", "10.0.2.2:" + std::to_string(wsm::product::kApiPort)}, {"authorization", "Bearer " + token}};
        CHECK(show(guest, "{}").status == 403);                                                         // not guest-reachable
        CHECK(show({{"host", host}}, "{}").status == 401);                                              // needs the API token
    }
    {   // diagnostics_allow_list: secrets on the root never reach the archive; tokens in logs are redacted.
        const std::map<fs::path, std::string> secrets = {
            {root_path / "api-token", "SECRET-api-token"},
            {root_path / "runtime/config/guest/password", "SECRET-guest-password"},
            {root_path / "runtime/config/guest/password.pending", "SECRET-password-pending"},
            {root_path / "runtime/config/instances/work/guest/id_ed25519", "SECRET-inst-key"},
            {root_path / "runtime/config/instances/work/guest/password", "SECRET-inst-password"},
            {root_path / "share-token", "SECRET-share-token"},
            {root_path / "interop-token", "SECRET-interop-token"},
            {root_path / "runtime/config/guest/id_ed25519", "SECRET-id-ed25519"},
            {root_path / "runtime/config/guest/known_hosts", "SECRET-known-hosts"},
            {root_path / "cache/tmp/wsm-payload/pw", "SECRET-payload-pw"}};
        for (const auto& [p, text] : secrets) {
            fs::create_directories(p.parent_path());
            std::ofstream(p) << text << "\n";
        }
        fs::create_directories(root_path / "logs");
        std::ofstream(root_path / "logs" / "runtime.log", std::ios::app)
            << "GET http://10.0.2.2:17622/0123456789abcdef0123456789abcdef/Documents 200\nAuthorization: Bearer abc\n"
            << "GET /x?token=QTOKEN1&a=1 /y?a=1&token=QTOKEN2#f /z#token=QTOKEN3\n"
            << "GET /o?api_token=QTOKEN4&access_token=QTOKEN5#ACCESS_TOKEN=QTOKEN6 /p?x-token=QTOKEN7\n"
            << "GET /fedcba9876543210fedcba9876543210&q /fedcba9876543210fedcba9876543211#frag\n"
            << "login password=QPASS1 ok; \"guest_password\": \"QPASS2\" passwd: QPASS3\n";
        fs::create_symlink(root_path / "api-token", root_path / "logs" / "planted.log");   // a link is never followed
        std::ofstream(base / "openprofile" / "quince" / "quince.conf", std::ios::app)
            << "[proxy]\nmode = manual\nserver = http://alice:hunter2@proxy.example:3128\n";
        const fs::path vm_toml = wsm::runtime::active_vm(root_path).vm_toml();
        const bool had_toml = fs::exists(vm_toml);
        if (!had_toml) {
            fs::create_directories(vm_toml.parent_path());
            std::ofstream(vm_toml) << "name = \"u4\"\nvnc_password = \"QPASS4\"\n";
        }
        const auto run_export = [&](const std::string& body) -> nlohmann::json {   // no CHECK inside: it returns 1
            auto exported = router.dispatch(req("POST", "/api/diagnostics/export", with(H, json_ct), body));
            if (exported.status != 202) return {{"ok", "status " + std::to_string(exported.status)}};
            const auto id = nlohmann::json::parse(exported.body).at("job").get<uint64_t>();
            nlohmann::json t;
            for (int i = 0; i < 1200; ++i) {   // up to 60 s: a loaded host is slow
                t = nlohmann::json::parse(router.dispatch(req("GET", "/api/jobs?id=" + std::to_string(id), H)).body);
                if (t.at("state") != "running") break;
                std::this_thread::sleep_for(50ms);
            }
            if (t.at("state") != "done") return {{"ok", "job " + t.dump()}};
            return t.at("result");
        };
        // P6 U4: the default folder is ~/Downloads, else HOME; a "dir" must be an existing absolute folder.
        fs::remove_all(home / "Downloads");
        auto res = run_export("{}");
        CHECK(res.at("ok") == true && fs::path(res.at("path").get<std::string>()).parent_path() == home);
        fs::remove(res.at("path").get<std::string>());
        fs::create_directories(home / "Downloads");
        res = run_export("{}");
        CHECK(res.at("ok") == true && fs::path(res.at("path").get<std::string>()).parent_path() == home / "Downloads");
        for (const char* bad : {R"({"dir":"relative/dir"})", R"({"dir":"/nonexistent-u4-dir"})", R"({"dir":7})"}) {
            const auto refused = run_export(bad);
            CHECK(refused.at("ok") == false && !refused.value("error", "").empty());
        }
        const fs::path chosen = base / "diag-out";
        fs::create_directories(chosen);
        res = run_export(nlohmann::json{{"dir", chosen.string()}}.dump());
        CHECK(res.at("ok") == true);
        const fs::path archive = res.at("path").get<std::string>();
        CHECK(archive.parent_path() == chosen && archive.filename().string().rfind("quince-diagnostics-", 0) == 0 &&
              archive.extension() == ".gz");
        struct stat ast{};
        CHECK(stat(archive.c_str(), &ast) == 0 && (ast.st_mode & 0777) == 0600);
        const std::string list = capture("/usr/bin/tar -tzf '" + archive.string() + "'");
        const std::string all = capture("/usr/bin/tar -xzOf '" + archive.string() + "'");
        CHECK(list.find("logs/runtime.log") != std::string::npos && list.find("system.json") != std::string::npos &&
              list.find("quince.conf") != std::string::npos && list.find("version.txt") != std::string::npos &&
              list.find("setup.json") != std::string::npos && list.find("vm.toml") != std::string::npos);
        CHECK(all.find(std::string("Quince ") + wsm::kWsmVersion) != std::string::npos && all.find("\"state\"") != std::string::npos &&
              all.find("kernel ") != std::string::npos);
        for (const char* name : {"api-token", "password", "share-token", "interop-token", "id_ed25519", "known_hosts", "pw", "planted", "guest/"})
            CHECK(list.find(name) == std::string::npos);
        for (const auto& [p, text] : secrets) CHECK(all.find(text) == std::string::npos);
        CHECK(all.find("QPASS") == std::string::npos && all.find("password=<redacted>") != std::string::npos);
        if (!had_toml) fs::remove(vm_toml);
        CHECK(all.find("0123456789abcdef0123456789abcdef") == std::string::npos && all.find("Bearer abc") == std::string::npos);
        CHECK(all.find("/<redacted>/Documents") != std::string::npos && all.find("hunter2") == std::string::npos);
        CHECK(all.find("QTOKEN") == std::string::npos && all.find("fedcba9876543210fedcba98765432") == std::string::npos);
        CHECK(all.find("?token=<redacted>&a=1") != std::string::npos && all.find("?api_token=<redacted>&access_token=<redacted>") != std::string::npos);
        CHECK(all.find("?x-token=<redacted>") != std::string::npos);
        CHECK(!fs::exists(root_path / "cache/tmp") || [&] {   // the staging folder is gone
            for (const auto& e : fs::directory_iterator(root_path / "cache/tmp"))
                if (e.path().filename().string().rfind("diagnostics-", 0) == 0) return false;
            return true;
        }());
        // Show in folder opens the report's folder through ctx.open_file.
        std::vector<fs::path> opened;
        ctx.open_file = [&](const fs::path& p) { opened.push_back(p); return true; };
        CHECK(router.dispatch(req("POST", "/api/diagnostics/show", with(H, json_ct), "{}")).status == 200);
        CHECK(opened == std::vector<fs::path>{chosen});
        ctx.open_file = nullptr;
    }
    {   // P6 U3: quince.conf from the Manager. Own config folder: the file starts with a comment.
        const auto profile = base / "u3profile";
        fs::create_directories(profile / "quince");
        setenv("XDG_CONFIG_HOME", profile.c_str(), 1);
        const auto conf = profile / "quince" / "quince.conf";
        std::ofstream(conf, std::ios::binary) << "# mine\n[interop]\nallow = code\n";
        auto post = [&](const std::string& body) { return router.dispatch(req("POST", "/api/settings/wsmacconfig", with(H, json_ct), body)); };
        auto get = [&] { return nlohmann::json::parse(router.dispatch(req("GET", "/api/settings/wsmacconfig", H)).body); };
        auto g = get();
        CHECK(g.at("values").at("automount.enabled") == true && g.at("values").at("proxy.mode") == "auto");
        CHECK(g.at("values").at("network.excludePorts") == "" && g.at("values").at("user.default") == "wsm");
        CHECK(g.at("interop_allow") == nlohmann::json::array({"code"}));   // shown, read-only
        CHECK(g.at("applies").at("interop.enabled") == "now" && g.at("applies").at("automount.enabled") == "next-start");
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
        CHECK(ok.status == 200 && nlohmann::json::parse(ok.body).at("applies") == "next-start");
        // L-106: allowHardLinks is off by default and reaches the WebDAV server at once.
        CHECK(g.at("values").at("automount.allowHardLinks") == false && g.at("applies").at("automount.allowHardLinks") == "now" && !share.allow_hard_links());
        auto hl = post(R"({"key":"automount.allowHardLinks","value":true})");
        CHECK(hl.status == 200 && nlohmann::json::parse(hl.body).at("applies") == "now" && share.allow_hard_links());
        CHECK(post(R"({"key":"automount.allowHardLinks","value":false})").status == 200 && !share.allow_hard_links());
        CHECK(post(R"({"key":"proxy.mode","value":"manual"})").status == 200);
        CHECK(post(R"({"key":"proxy.server","value":"127.0.0.1:3128"})").status == 200);
        CHECK(post(R"({"key":"network.excludePorts","value":"5432,6379"})").status == 200);
        g = get();
        CHECK(g.at("values").at("automount.enabled") == false && g.at("values").at("proxy.mode") == "manual");
        CHECK(g.at("values").at("proxy.server") == "127.0.0.1:3128" && g.at("values").at("network.excludePorts") == "5432,6379");
        CHECK(g.at("warnings").empty());
        CHECK(slurp(conf).rfind("# mine\n[interop]\nallow = code\n[automount]\nenabled = false\n", 0) == 0);
        CHECK(!fs::exists(profile / "quince" / "quince.conf.wsmac-tmp"));
        {   // G1: interop.allow is file only, and says so; runtime.graphics is settable for the next start.
            auto allow = post(R"({"key":"interop.allow","value":"code"})");
            CHECK(allow.status == 400 && nlohmann::json::parse(allow.body).at("error").get<std::string>().find("file only") != std::string::npos);
            auto gfx = post(R"({"key":"runtime.graphics","value":"vmware-svga"})");
            CHECK(gfx.status == 200 && nlohmann::json::parse(gfx.body).at("applies") == "next-start");
            CHECK(post(R"({"key":"runtime.graphics","value":"x"})").status == 400);
            g = get();
            CHECK(g.at("values").at("runtime.graphics") == "vmware-svga" && g.at("applies").at("runtime.graphics") == "next-start");
            CHECK(post(R"({"key":"runtime.graphics","value":"reims-vgpu"})").status == 200);
        }
        // L3: a symlinked quince.conf stays a link; the value lands in its target
        fs::remove(conf);
        std::ofstream(profile / "real.ini", std::ios::binary) << "[user]\ndefault=a\n";
        fs::create_symlink(profile / "real.ini", conf);
        CHECK(post(R"({"key":"user.default","value":"b"})").status == 200);
        CHECK(fs::is_symlink(conf));
        CHECK(slurp(profile / "real.ini") == "[user]\ndefault = b\n");
    }
    {   // KB-1/KB-2: [keyboard] from Settings > Keyboard, applied at once (no macOS restart).
        const auto profile = base / "kbprofile";
        fs::create_directories(profile / "quince");
        setenv("XDG_CONFIG_HOME", profile.c_str(), 1);
        const auto conf = profile / "quince" / "quince.conf";
        std::ofstream(conf, std::ios::binary) << "# mine\n";
        std::vector<wsm::runtime::KeyboardMap> applied;
        ctx.apply_keyboard = [&](const wsm::runtime::KeyboardMap& k) { applied.push_back(k); };
        auto post = [&](const std::string& body) { return router.dispatch(req("POST", "/api/settings/wsmacconfig", with(H, json_ct), body)); };
        auto get = [&] { return nlohmann::json::parse(router.dispatch(req("GET", "/api/settings/wsmacconfig", H)).body); };
        auto g = get();
        CHECK(g.at("values").at("keyboard.preset") == "pc-style" && g.at("values").at("keyboard.leftCtrl") == "default");
        CHECK(g.at("values").at("keyboard.translateShortcuts") == false && g.at("values").at("keyboard.captureSystemKeys") == false);
        CHECK(g.at("applies").at("keyboard.preset") == "now" && g.at("applies").at("keyboard.captureSystemKeys") == "now");
        // keyboard_map: what each key sends after the preset and overrides (the Manager's key test).
        CHECK(g.at("keyboard_map") == nlohmann::json({{"leftCtrl", "command"}, {"rightCtrl", "command"}, {"leftSuper", "control"},
                                                       {"rightSuper", "control"}, {"leftAlt", "option"}, {"rightAlt", "option"},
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
        CHECK(g.at("keyboard_map").at("leftCtrl") == "control" && g.at("keyboard_map").at("leftSuper") == "command");
        CHECK(g.at("keyboard_map").at("capsLock") == "escape");
        // Refused: unknown keys and values, and a change that would leave no Command key.
        CHECK(post(R"({"key":"keyboard.leftShift","value":"command"})").status == 400);
        CHECK(post(R"({"key":"keyboard.leftSuper","value":"cmd"})").status == 400);
        CHECK(post(R"({"key":"keyboard.preset","value":"linux"})").status == 400);
        CHECK(post(R"({"key":"keyboard.leftSuper","value":"option"})").status == 200);   // right Win is still Command
        const auto applied_before = applied.size();
        auto refused = post(R"({"key":"keyboard.rightSuper","value":"none"})");
        CHECK(refused.status == 400 &&
              nlohmann::json::parse(refused.body).at("error").get<std::string>().find("no Command key") != std::string::npos);
        CHECK(applied.size() == applied_before);   // nothing applied
        CHECK(slurp(conf) == "# mine\n[keyboard]\npreset = mac-style\ncaptureSystemKeys = false\ntranslateShortcuts = true\ncapsLock = escape\nleftSuper = option\n");
        // Other keys do not touch the keyboard.
        CHECK(post(R"({"key":"user.default","value":"kb"})").status == 200 && applied.size() == applied_before);
        // Back to pc-style: Capture stays as it is (L-603, kept simple).
        CHECK(post(R"({"key":"keyboard.captureSystemKeys","value":true})").status == 200);
        CHECK(post(R"({"key":"keyboard.preset","value":"pc-style"})").status == 200);
        CHECK(get().at("values").at("keyboard.captureSystemKeys") == true && applied.back().capture_system_keys);
        ctx.apply_keyboard = nullptr;
        // WSMac B-6 [input] scrollDirection: shown, saved and given to the wheel path at once.
        std::vector<bool> scroll;
        ctx.apply_scroll = [&](bool natural) { scroll.push_back(natural); };
        g = get();
        CHECK(g.at("values").at("input.scrollDirection") == "traditional" && g.at("applies").at("input.scrollDirection") == "now");
        ok = post(R"({"key":"input.scrollDirection","value":"natural"})");
        CHECK(ok.status == 200 && nlohmann::json::parse(ok.body).at("applies") == "now");
        CHECK(scroll == std::vector<bool>{true} && get().at("values").at("input.scrollDirection") == "natural");
        CHECK(post(R"({"key":"input.scrollDirection","value":"up"})").status == 400 && scroll.size() == 1);
        CHECK(post(R"({"key":"input.scrollDirection","value":"traditional"})").status == 200 && scroll == std::vector<bool>({true, false}));
        CHECK(post(R"({"key":"user.default","value":"kb2"})").status == 200 && scroll.size() == 2);   // other keys do not touch it
        ctx.apply_scroll = nullptr;
        // Auto-update [update]: shown and saved like any settable key.
        CHECK(get().at("values").at("update.check") == "daily" && get().at("values").at("update.channel") == "stable");
        CHECK(post(R"({"key":"update.check","value":"off"})").status == 200 && get().at("values").at("update.check") == "off");
        CHECK(post(R"({"key":"update.channel","value":"beta"})").status == 400);
        CHECK(post(R"({"key":"update.check","value":"daily"})").status == 200);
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
        // The default: no guest link, so no guest command runs.
        CHECK(router.dispatch(req("POST", "/api/settings/file-access/open", with(H, json_ct), "{}")).status == 409);
    }
    {   // Dynamic resources M4 (core part): job cancel, the runtime's storage, resources, maxDiskSize.
        const auto post = [&](const std::string& path, const std::string& body) { return router.dispatch(req("POST", path, with(H, json_ct), body)); };
        CHECK(post("/api/jobs/cancel", R"({"id":"x"})").status == 400);
        CHECK(post("/api/jobs/cancel", R"({"id":99999})").status == 404);
        const auto plain = jobs.start("plain-test", [] { return nlohmann::json{{"ok", true}}; });
        CHECK(post("/api/jobs/cancel", nlohmann::json{{"id", plain}}.dump()).status == 409);
        const auto disk = runtime.current().vm_dir() / "disk.qcow2";
        fs::create_directories(disk.parent_path());
        std::ofstream(disk, std::ios::binary) << "QFI";
        // Alpha T2: Storage named the volume wrongly; on Linux it is the disk's mount point.
        const auto stj = nlohmann::json::parse(router.dispatch(req("GET", "/api/system/storage", H)).body);
        CHECK(stj.at("drive") == wsm::runtime::mount_point_of(fs::canonical(disk), wsm::runtime::read_mounts()));
        CHECK(stj.at("free_bytes").get<uint64_t>() > 0 && stj.contains("bus") && stj.contains("slow"));
        fs::remove(disk);
        auto res = nlohmann::json::parse(router.dispatch(req("GET", "/api/settings/resources", H)).body);
        CHECK(res.contains("host_commit_free_mib") && res.at("host_mib").get<uint64_t>() > 0 && res.at("host_cpus").get<int>() > 0);
        auto cfg = nlohmann::json::parse(router.dispatch(req("GET", "/api/settings/wsmacconfig", H)).body);
        CHECK(cfg.at("applies").at("resources.maxDiskSize") == "now" && cfg.at("values").contains("resources.maxDiskSize"));
    }
    {   // alpha integration (storage and disk routes, P3 D1): not guest-reachable.
        const Headers guest = {{"host", "10.0.2.2:" + std::to_string(wsm::product::kApiPort)},
                               {"authorization", "Bearer " + token}, {"content-type", "application/json"}};
        for (const char* p : {"/api/settings/storage", "/api/settings/disk"})
            CHECK(router.dispatch(req("GET", p, guest)).status == 403);
        for (const char* p : {"/api/settings/storage/move", "/api/settings/storage/move/resume",
                              "/api/settings/storage/move/rollback", "/api/settings/storage/cleanup", "/api/settings/disk",
                              "/api/vm/compact"})
            CHECK(router.dispatch(req("POST", p, guest, "{}")).status == 403);
    }
    {   // Dynamic resources M4 (storage, move journal and disk part; moved back from the P4 test by P3 D1).
        const auto post = [&](const std::string& path, const std::string& body) { return router.dispatch(req("POST", path, with(H, json_ct), body)); };
        const auto error_of = [](const wsm::http::HttpResponse& r) { return nlohmann::json::parse(r.body).value("error", ""); };
        auto storage_reply = router.dispatch(req("GET", "/api/settings/storage", H));
        CHECK(storage_reply.status == 200);
        auto sj = nlohmann::json::parse(storage_reply.body);
        CHECK(sj.at("ok") == true && sj.contains("path") && sj.contains("used_bytes") && sj.at("free_bytes").get<uint64_t>() > 0 &&
              sj.at("move").is_null() && sj.at("not_moved").is_array());
        // D1: later features are refused, not silently ignored.
        const std::string dest = (base / "storage-dest").string();
        CHECK(post("/api/settings/storage/move", nlohmann::json{{"destination", dest}, {"instance", "a"}}.dump()).status == 400);
        CHECK(post("/api/settings/storage/move", nlohmann::json{{"destination", dest}, {"allow_removable", true}}.dump()).status == 400);
        CHECK(post("/api/settings/storage/move", R"({"destination":"relative"})").status == 400);
        CHECK(post("/api/settings/storage/move", R"({"destination":5})").status == 400);
        CHECK(post("/api/settings/storage/move", R"({"destination":"/usr/quince"})").status == 400);
        // ~/Quince-share (the default share) is never storage.
        const auto in_share = post("/api/settings/storage/move", nlohmann::json{{"destination", (home / wsm::product::kShareName / "x").string()}}.dump());
        CHECK(in_share.status == 400 && error_of(in_share).find("shared") != std::string::npos);
        const auto pid_file = runtime.current().vm_dir() / "qemu.pid";
        fs::create_directories(pid_file.parent_path());
        std::ofstream(pid_file) << getpid();
        auto running = post("/api/settings/storage/move", nlohmann::json{{"destination", dest}}.dump());
        CHECK(running.status == 409 && error_of(running).find("Stop ") == 0);
        fs::remove(pid_file);
        CHECK(!fs::exists(dest));
        {   // final review M4: no destination: the picker runs in its own non-serial job; its result is the move's start.
            const auto result_of = [&](const wsm::http::HttpResponse& started) {
                const auto id = nlohmann::json::parse(started.body).at("job").get<uint64_t>();
                nlohmann::json st;
                for (int i = 0; i < 200; ++i) {
                    st = nlohmann::json::parse(router.dispatch(req("GET", "/api/jobs?id=" + std::to_string(id), H)).body);
                    if (st.at("state") != "running") break;
                    std::this_thread::sleep_for(10ms);
                }
                return st;
            };
            std::string pick;
            ctx.pick_storage = [&] { return pick; };
            auto started = post("/api/settings/storage/move", "{}");
            auto st = result_of(started);
            CHECK(started.status == 202 && st.at("kind") == "storage-dialog" && st.at("result").at("cancelled") == true);
            pick = "/usr/quince";   // the picked folder gets the same checks as a destination
            st = result_of(post("/api/settings/storage/move", "{}"));
            CHECK(st.at("result").at("ok") == false && !st.at("result").contains("job"));
            ctx.pick_storage = nullptr;
        }
        CHECK(post("/api/settings/storage/move/resume", "{}").status == 409);
        CHECK(post("/api/settings/storage/move/rollback", "{}").status == 409);
        CHECK(post("/api/settings/storage/cleanup", "{}").status == 409);
        // pending_journal_blocks_start_and_setup
        const auto journal = wsm::runtime::move_journal_path(root_path);
        fs::create_directories(journal.parent_path());
        std::ofstream(journal) << R"({"state":"copying","to":"/x/Quince-Runtime","src":[],"files":[],"dirs":[]})";
        auto blocked = post("/api/vm/start", "{}");
        CHECK(blocked.status == 409 && error_of(blocked) == wsm::runtime::kMoveUnfinished);
        blocked = post("/api/setup/begin", R"({"license_accepted":true})");
        CHECK(blocked.status == 409 && error_of(blocked) == wsm::runtime::kMoveUnfinished);
        blocked = post("/api/setup/repair", "{}");   // I1: it starts macOS itself
        CHECK(blocked.status == 409 && error_of(blocked) == wsm::runtime::kMoveUnfinished);
        CHECK(post("/api/settings/storage/cleanup", "{}").status == 409);   // not switched
        {   // final review M7: nor a compaction (the move copies the disk)
            std::string why;
            CHECK(!runtime.compact(why) && why == wsm::runtime::kMoveUnfinished);
        }
        CHECK(post("/api/settings/storage/move", nlohmann::json{{"destination", dest}}.dump()).status == 409);   // one at a time
        // M1: resource, GPU and disk changes wait for the move too (instance routes: P4)
        for (const auto& [path, body] : std::vector<std::pair<std::string, std::string>>{
                 {"/api/settings/resources", R"({"cpus":2,"memory_mib":4096})"},
                 {"/api/settings/gpu", R"({"gpu":"auto"})"},
                 {"/api/settings/disk", R"({"size_gib":160})"},
                 {"/api/settings/ssh", R"({"port":2299})"}}) {   // final review I1: reims-ctl set writes vm.toml
            blocked = post(path, body);
            if (blocked.status != 409 || error_of(blocked) != wsm::runtime::kMoveUnfinished) std::cerr << path << ": " << blocked.body << "\n";
            CHECK(blocked.status == 409 && error_of(blocked) == wsm::runtime::kMoveUnfinished);
        }
        sj = nlohmann::json::parse(router.dispatch(req("GET", "/api/settings/storage", H)).body);
        CHECK(sj.at("move").at("state") == "copying");
        {   // I3: a switch can be rolled back (here the plain folders were not switched yet)
            nlohmann::json sw = {{"state", "switching"}, {"to", (base / "nowhere" / "Quince-Runtime").string()},
                                 {"src", nlohmann::json::array()}, {"old", nlohmann::json::array()}, {"files", nlohmann::json::array()},
                                 {"dirs", nlohmann::json::array()}};
            for (const auto& l : {root_path / "runtime/reims-ctl/vms", root_path / "runtime/reims-ctl/installers", root_path / "cache/tmp"}) {
                fs::create_directories(l);
                sw["src"].push_back(l.string());
                sw["old"].push_back(l.string() + ".pre-move");
            }
            std::ofstream(journal, std::ios::trunc) << sw.dump();
            const auto rb = post("/api/settings/storage/move/rollback", "{}");
            CHECK(rb.status == 202);
            const auto id = nlohmann::json::parse(rb.body).at("job").get<uint64_t>();
            nlohmann::json st;
            for (int i = 0; i < 200; ++i) {
                st = nlohmann::json::parse(router.dispatch(req("GET", "/api/jobs?id=" + std::to_string(id), H)).body);
                if (st.at("state") != "running") break;
                std::this_thread::sleep_for(10ms);
            }
            if (st.value("result", nlohmann::json::object()).value("ok", false) != true) std::cerr << st.dump() << "\n";
            CHECK(st.at("state") == "done" && st.at("result").at("ok") == true && !fs::exists(journal));
            fs::create_directories(journal.parent_path());
        }
        std::ofstream(journal, std::ios::trunc) << R"({"state":"switched","proven":false,"to":"/x/Quince-Runtime","src":[]})";
        CHECK(error_of(post("/api/settings/storage/cleanup", "{}")) == "Start macOS once from the new location first.");
        CHECK(post("/api/settings/storage/cleanup", "{}").status == 409);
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
              dj.at("max_bytes").get<uint64_t>() >= (64ull << 30) && dj.at("grow_pending") == false &&
              dj.at("host_free_bytes").get<uint64_t>() > 0);
        CHECK(post("/api/settings/disk", R"({"size_gib":"160"})").status == 400);
        CHECK(post("/api/settings/disk", R"({"size_gib":160,"restart":"yes"})").status == 400);
        auto smaller = post("/api/settings/disk", R"({"size_gib":100})");
        CHECK(smaller.status == 400 && error_of(smaller).find("smaller") != std::string::npos);
        const uint64_t max_gib = dj.at("max_bytes").get<uint64_t>() >> 30;   // resources.maxDiskSize
        auto too_big = post("/api/settings/disk", nlohmann::json{{"size_gib", max_gib + 1}}.dump());
        CHECK(too_big.status == 400 && error_of(too_big).find("resources.maxDiskSize") != std::string::npos);
        std::ofstream(pid_file) << getpid();
        CHECK(post("/api/settings/disk", R"({"size_gib":160})").status == 409);
        fs::remove(pid_file);
        fs::remove(disk);
        // Free up space: scheduled for the next idle time.
        const auto compact = post("/api/vm/compact", "{}");
        CHECK(compact.status == 200 && nlohmann::json::parse(compact.body).at("scheduled") == true);
        CHECK(fs::exists(root_path / "runtime" / "config" / "compact-pending"));
        fs::remove(root_path / "runtime" / "config" / "compact-pending");
    }
    {   // A6 / P4 X1: the app install routes. The source is checked first; the Manager's drop-in (no
        // accept_license) keeps WSM's silent Xcode licence (Q-P4-2); the CLI's explicit fields reach
        // the installer. The installer's ssh is held, so the job stays busy until released.
        const auto settle = [&] { for (int i = 0; i < 200 && installer.busy(); ++i) std::this_thread::sleep_for(50ms); };
        const auto post = [&](const char* path, const std::string& body) { return router.dispatch(req("POST", path, with(H, json_ct), body)); };
        const auto error_of = [](const wsm::http::HttpResponse& r) { return nlohmann::json::parse(r.body).value("error", ""); };
        auto refused = post("/api/apps/install", R"({"path":"/etc/passwd"})");
        CHECK(refused.status == 400);
        CHECK(error_of(refused) == std::get<std::string>(wsm::runtime::check_install_source("/etc/passwd", false, {}, {})));
        const fs::path xip = base / "Xcode.xip";   // outside every share: needs chosen_by_user
        std::ofstream(xip) << "xip";
        CHECK(post("/api/apps/install", nlohmann::json{{"path", xip.string()}}.dump()).status == 400);
        CHECK(post("/api/apps/install", nlohmann::json{{"path", xip.string()}, {"chosen_by_user", "yes"}}.dump()).status == 400);
        const fs::path in_share = base / "shared here" / "Tool.dmg";   // inside a share saved above
        std::ofstream(in_share) << "dmg";
        CHECK(post("/api/apps/add-builtin", R"({"path":"/etc/passwd"})").status == 400);   // checked before start_builtin
        // A running runtime (this process as its QEMU) and a connected link: the job waits at ssh.
        const auto pid_file = runtime.current().vm_dir() / "qemu.pid";
        fs::create_directories(pid_file.parent_path());
        std::ofstream(pid_file) << getpid();
        const auto toml = runtime.current().vm_toml();
        const bool had_toml = fs::exists(toml);
        if (!had_toml) std::ofstream(toml) << "name = \"" << runtime.current().name << "\"\n";
        install_link.start();
        for (int i = 0; i < 200 && !install_link.connected(); ++i) std::this_thread::sleep_for(10ms);
        CHECK(install_link.connected());
        settle();
        struct Release { std::atomic<bool>& hold; ~Release() { hold = false; } } release{ssh_hold};   // a failed CHECK never hangs
        ssh_hold = true;
        ssh_entered = false;
        CHECK(post("/api/apps/install", nlohmann::json{{"path", xip.string()}, {"chosen_by_user", true}}.dump()).status == 200);
        auto s = installer.status();
        CHECK(s.accept_xcode_license && !s.ios_platform && s.opens);
        for (int i = 0; i < 400 && !ssh_entered; ++i) std::this_thread::sleep_for(10ms);
        CHECK(ssh_entered);
        auto busy_install = post("/api/apps/install", nlohmann::json{{"path", in_share.string()}}.dump());
        CHECK(busy_install.status == 409);
        CHECK(post("/api/apps/add-builtin", R"({"path":"/Applications/Safari.app"})").status == 409);
        ssh_hold = false;
        settle();
        CHECK(post("/api/apps/install", nlohmann::json{{"path", xip.string()}, {"chosen_by_user", true}, {"accept_license", false},
                                                       {"ios_platform", true}, {"open_after", false}}.dump()).status == 200);
        s = installer.status();
        CHECK(!s.accept_xcode_license && s.ios_platform && !s.opens);
        settle();
        const auto stj = nlohmann::json::parse(installer.status_json());
        CHECK(stj.at("accept_xcode_license") == false && stj.at("ios_platform") == true);
        const auto status_route = nlohmann::json::parse(router.dispatch(req("GET", "/api/apps/install/status", H)).body);
        CHECK(status_route == stj);
        install_link.stop();
        fs::remove(pid_file);
        if (!had_toml) fs::remove(toml);
    }
    {   // A6 remove and icon: a guest app is removed through the guest command, with its PNG icon.
        wsm::runtime::AppBundleInfo a;
        a.id = "com.example.Hello";
        a.name = "Hello";
        a.bundle_path = "/Applications/Hello World.app";
        { std::lock_guard<std::mutex> l(apps_mu); apps.upsert(a); }
        const auto icon = wsm::runtime::app_icon_file(root, a.id, ".png");
        fs::create_directories(fs::path(icon).parent_path());
        std::ofstream(icon, std::ios::binary) << "\x89PNG\r\n";
        auto got = router.dispatch(req("GET", "/api/apps/icon?id=com.example.Hello", H));
        CHECK(got.status == 200 && got.content_type == "image/png" && got.body.rfind("\x89PNG", 0) == 0);
        CHECK(router.dispatch(req("GET", "/api/apps/icon?id=..%2F..%2Fsecret", H)).status == 404);
        std::mutex ran_mu;
        std::vector<std::string> ran;
        std::vector<std::string> removed_ids;
        ctx.guest_command = [&](const std::string& c, std::string*) { std::lock_guard<std::mutex> l(ran_mu); ran.push_back(c); return 0; };
        ctx.on_app_removed = [&](const wsm::runtime::AppBundleInfo& info) { removed_ids.push_back(info.id); };
        auto rm = router.dispatch(req("POST", "/api/apps/remove", with(H, json_ct), R"({"id":"com.example.Hello"})"));
        CHECK(rm.status == 200 && nlohmann::json::parse(rm.body).at("ok") == true);
        CHECK(removed_ids == std::vector<std::string>{"com.example.Hello"} && !fs::exists(icon));
        for (int i = 0; i < 200; ++i) {
            { std::lock_guard<std::mutex> l(ran_mu); if (!ran.empty()) break; }
            std::this_thread::sleep_for(10ms);
        }
        {
            std::lock_guard<std::mutex> l(ran_mu);
            CHECK(ran.size() == 1 && ran[0] == "pkill -f '/Applications/Hello World.app/Contents/MacOS/'; sudo rm -rf '/Applications/Hello World.app'");
        }
        CHECK(slurp(root_path / "runtime/config/hidden-apps.txt").find("com.example.Hello\n") != std::string::npos);
        struct stat hst{};   // through the secret writer: 0600
        CHECK(stat((root_path / "runtime/config/hidden-apps.txt").c_str(), &hst) == 0 && (hst.st_mode & 0777) == 0600);
        CHECK(router.dispatch(req("GET", "/api/apps/icon?id=com.example.Hello", H)).status == 404);
        ctx.guest_command = nullptr;
        ctx.on_app_removed = nullptr;
    }
    {   // P2-JOBS: a route's guest command holds ctx.guest_busy while it runs; a job holds jobs.any_running().
        wsm::runtime::AppBundleInfo a;
        a.id = "com.example.Busy";
        a.name = "Busy";
        a.bundle_path = "/Applications/Busy.app";
        { std::lock_guard<std::mutex> l(apps_mu); apps.upsert(a); }
        std::promise<void> release;
        auto gate = release.get_future().share();
        std::atomic<bool> entered{false};
        ctx.guest_command = [&](const std::string&, std::string*) { entered = true; gate.wait(); return 0; };
        CHECK(ctx.guest_busy == 0 && !jobs.any_running());
        CHECK(router.dispatch(req("POST", "/api/apps/remove", with(H, json_ct), R"({"id":"com.example.Busy"})")).status == 200);
        for (int i = 0; i < 200 && !entered; ++i) std::this_thread::sleep_for(10ms);
        CHECK(entered && ctx.guest_busy == 1);
        release.set_value();
        for (int i = 0; i < 200 && ctx.guest_busy != 0; ++i) std::this_thread::sleep_for(10ms);
        CHECK(ctx.guest_busy == 0);
        ctx.guest_command = nullptr;
        std::promise<void> job_release;
        auto job_gate = job_release.get_future().share();
        jobs.start("p2jobs-test", [job_gate] { job_gate.wait(); return nlohmann::json::object(); });
        CHECK(jobs.any_running());
        job_release.set_value();
        for (int i = 0; i < 200 && jobs.any_running(); ++i) std::this_thread::sleep_for(10ms);
        CHECK(!jobs.any_running());
    }
    {   // P5 Q1: the quit route takes the API token like every route, then quinced's own exit path.
        int quits = 0;
        ctx.request_quit = [&] { ++quits; };
        CHECK(router.dispatch(req("POST", "/api/quit", {{"host", host}, {"content-type", "application/json"}}, "{}")).status == 401 && quits == 0);
        CHECK(router.dispatch(req("POST", "/api/quit", with(H, json_ct), "{}")).status == 202 && quits == 1);
        ctx.request_quit = nullptr;
        CHECK(router.dispatch(req("POST", "/api/quit", with(H, json_ct), "{}")).status == 501);
    }
    {   // P3 N2: GET /api/settings/wsmacconfig shows the proxy Automatic finds (env, then GNOME via ctx.gsettings; never the real dconf).
        for (const char* v : {"http_proxy", "HTTP_PROXY", "https_proxy", "HTTPS_PROXY", "no_proxy", "NO_PROXY"}) unsetenv(v);
        std::string mode = "'manual'\n";
        ctx.gsettings = [&](const std::vector<std::string>& argv, std::string* out) {
            std::string v;
            if (argv.size() == 3 && argv[1] == "org.gnome.system.proxy" && argv[2] == "mode") v = mode;
            else if (argv.size() == 3 && argv[1] == "org.gnome.system.proxy.http" && argv[2] == "host") v = "'proxy.corp'\n";
            else if (argv.size() == 3 && argv[1] == "org.gnome.system.proxy.http" && argv[2] == "port") v = "8080\n";
            else if (argv.size() == 3 && argv[1] == "org.gnome.system.proxy" && argv[2] == "ignore-hosts") v = "['localhost', '*.corp']\n";
            if (out) *out = v;
            return v.empty() ? 1 : 0;
        };
        const auto eff = [&] { return nlohmann::json::parse(router.dispatch(req("GET", "/api/settings/wsmacconfig", H)).body).at("proxy_effective").get<std::string>(); };
        const auto ttl = ctx.host_proxy_ttl;
        ctx.host_proxy_ttl = std::chrono::milliseconds(0);   // an earlier GET's reading is not reused
        CHECK(eff() == "http proxy.corp:8080; skipped for localhost, *.corp");
        ctx.host_proxy_ttl = ttl;   // final review M3: within the TTL GNOME is not asked again
        mode = "'none'\n";
        CHECK(eff() == "http proxy.corp:8080; skipped for localhost, *.corp");
        ctx.host_proxy_ttl = std::chrono::milliseconds(0);
        mode = "'auto'\n";
        CHECK(eff().rfind("No proxy. Your system uses an automatic proxy script", 0) == 0);
        mode = "'none'\n";
        CHECK(eff() == "No proxy");
        ctx.gsettings = nullptr;
        ctx.host_proxy_ttl = ttl;
    }
    {   // P3 M3 (M2 review): the Linux theme route. Theme and accent persist; "system" accent is GNOME's accent-color.
        std::string accent_color = "'purple'\n";
        int gs_rc = 0;
        std::vector<std::vector<std::string>> gs_calls;
        ctx.gsettings = [&](const std::vector<std::string>& argv, std::string* out) {
            gs_calls.push_back(argv);
            if (out) *out = accent_color;
            return gs_rc;
        };
        const auto theme = [&] { return nlohmann::json::parse(router.dispatch(req("GET", "/api/settings/theme", H)).body); };
        auto t = theme();
        CHECK(t.at("theme") == "system" && t.at("accent") == "system" && t.at("accent_system") == "#9141ac" && t.at("style") == "orchard");
        CHECK(!gs_calls.empty() && gs_calls.back() == std::vector<std::string>({"get", "org.gnome.desktop.interface", "accent-color"}));
        CHECK(router.dispatch(req("POST", "/api/settings/theme", with(H, json_ct), R"({"theme":"dark","accent":"#3FB6FF"})")).status == 200);
        t = theme();
        CHECK(t.at("theme") == "dark" && t.at("accent") == "#3fb6ff");
        CHECK(router.dispatch(req("POST", "/api/settings/theme", with(H, json_ct), R"({"theme":"light"})")).status == 200);
        CHECK(theme().at("theme") == "light" && theme().at("accent") == "#3fb6ff");   // a missing field is kept
        for (const char* bad : {R"({"theme":"blue"})", R"({"accent":"#12345"})", R"({"accent":"#gggggg"})", R"({"theme":1})"})
            CHECK(router.dispatch(req("POST", "/api/settings/theme", with(H, json_ct), bad)).status == 400);
        CHECK(theme().at("theme") == "light" && theme().at("accent") == "#3fb6ff");   // a bad value leaves the file alone
        // Style: an allowlist of five colour styles, default orchard; an unknown value in the file (an old "fluent") reads as orchard.
        CHECK(theme().at("style") == "orchard");
        CHECK(router.dispatch(req("POST", "/api/settings/theme", with(H, json_ct), R"({"style":"Pear"})")).status == 200);
        CHECK(theme().at("style") == "pear" && theme().at("theme") == "light" && theme().at("accent") == "#3fb6ff");
        for (const char* s : {"graphite", "evergreen", "high-contrast", "orchard"}) {
            CHECK(router.dispatch(req("POST", "/api/settings/theme", with(H, json_ct), nlohmann::json{{"style", s}}.dump())).status == 200);
            CHECK(theme().at("style") == s);
        }
        for (const char* bad : {R"({"style":"fluent"})", R"({"style":""})", R"({"style":1})", R"({"style":"pear\naccent=#000000"})"})
            CHECK(router.dispatch(req("POST", "/api/settings/theme", with(H, json_ct), bad)).status == 400);
        CHECK(theme().at("style") == "orchard" && theme().at("accent") == "#3fb6ff");
        std::ofstream(fs::path(ctx.root) / "runtime/config/theme") << "theme=dark\naccent=system\nstyle=fluent\n";
        CHECK(theme().at("style") == "orchard" && theme().at("theme") == "dark");
        std::ofstream(fs::path(ctx.root) / "runtime/config/theme") << "theme=dark\naccent=system\nstyle=Pear\n";
        CHECK(theme().at("style") == "pear");   // a hand-edited name in any case reads lowercased
        CHECK(router.dispatch(req("POST", "/api/settings/theme", with(H, json_ct), R"({"theme":"light","accent":"#3fb6ff"})")).status == 200);
        CHECK(router.dispatch(req("POST", "/api/settings/theme", with(H, json_ct), R"({"accent":"system"})")).status == 200);
        for (const auto& [name, hex] : std::vector<std::pair<std::string, std::string>>{
                 {"blue", "#3584e4"}, {"teal", "#2190a4"}, {"green", "#3a944a"}, {"yellow", "#c88800"}, {"orange", "#ed5b00"},
                 {"red", "#e62d42"}, {"pink", "#d56199"}, {"slate", "#6f8396"}}) {
            accent_color = "'" + name + "'\n";
            CHECK(theme().at("accent_system") == hex);
        }
        accent_color = "'chartreuse'\n";
        CHECK(theme().at("accent_system") == "#3584e4");   // an unknown name: the default
        accent_color = "'red'\n"; gs_rc = 1;
        CHECK(theme().at("accent_system") == "#3584e4");   // no gsettings or no key: the default
        ctx.gsettings = nullptr;
        // The default runner, against a fake gsettings script of this test (never the real dconf): argv, output, exit code, hang.
        const fs::path gs_log = base / "gsettings.log", gs_bin = base / "fake-gsettings";
        std::ofstream(gs_bin) << "#!/bin/sh\necho \"$@\" >> \"" << gs_log.string() << "\"\n"
            "[ \"$1\" = get ] && echo \"'teal'\"\n[ -n \"$FAKE_GS_HANG\" ] && sleep 30\nexit ${FAKE_GS_RC:-0}\n";
        fs::permissions(gs_bin, fs::perms::owner_all);
        ctx.gsettings_bin = gs_bin.string();   // from here on, no route can reach the real gsettings
        CHECK(theme().at("accent_system") == "#2190a4" && slurp(gs_log) == "get org.gnome.desktop.interface accent-color\n");
        CHECK(router.dispatch(req("POST", "/api/settings/theme", with(H, json_ct), R"({"accent":"#3FB6FF"})")).status == 200);
        CHECK(theme().at("accent_system") == "#3584e4" && slurp(gs_log) == "get org.gnome.desktop.interface accent-color\n");   // a fixed accent does not ask GNOME
        setenv("FAKE_GS_RC", "1", 1);
        CHECK(router.dispatch(req("POST", "/api/settings/theme", with(H, json_ct), R"({"accent":"system"})")).status == 200);
        CHECK(theme().at("accent_system") == "#3584e4");   // a failing gsettings: the default
        unsetenv("FAKE_GS_RC");
        setenv("FAKE_GS_HANG", "1", 1);
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(theme().at("accent_system") == "#3584e4" && std::chrono::steady_clock::now() - t0 < 8s);   // a hang is killed after 3 s
        unsetenv("FAKE_GS_HANG");
    }
    {   // P3 M3: Pin to dash. Reads and writes org.gnome.shell favorite-apps, changing only quince.<id>.desktop.
        wsm::runtime::AppBundleInfo a;
        a.id = "com.apple.Safari";
        a.name = "Safari";
        a.bundle_path = "/Applications/Safari.app";
        { std::lock_guard<std::mutex> l(apps_mu); apps.upsert(a); }
        std::string favorites = "['org.gnome.Nautilus.desktop']";
        std::vector<std::vector<std::string>> sets;
        ctx.gsettings = [&](const std::vector<std::string>& argv, std::string* out) {
            if (argv.size() == 3 && argv[0] == "get") { if (out) *out = favorites + "\n"; return 0; }
            sets.push_back(argv);
            if (argv.size() == 4 && argv[0] == "set") favorites = argv[3];
            return 0;
        };
        auto pin = router.dispatch(req("POST", "/api/apps/pin", with(H, json_ct), R"({"id":"com.apple.Safari","pinned":true})"));
        CHECK(pin.status == 200 && sets.size() == 1);
        CHECK(sets.size() == 1 && sets[0] == std::vector<std::string>({"set", "org.gnome.shell", "favorite-apps",
            "['org.gnome.Nautilus.desktop', 'quince.com.apple.Safari.desktop']"}));
        pin = router.dispatch(req("POST", "/api/apps/pin", with(H, json_ct), R"({"id":"com.apple.Safari","pinned":true})"));
        CHECK(pin.status == 200 && sets.size() == 1);   // already pinned: nothing written
        pin = router.dispatch(req("POST", "/api/apps/pin", with(H, json_ct), R"({"id":"com.apple.Safari","pinned":false})"));
        CHECK(pin.status == 200 && sets.size() == 2 && favorites == "['org.gnome.Nautilus.desktop']");
        pin = router.dispatch(req("POST", "/api/apps/pin", with(H, json_ct), R"({"id":"com.example.Nope","pinned":true})"));
        CHECK(pin.status == 404 && sets.size() == 2);
        pin = router.dispatch(req("POST", "/api/apps/pin", with(H, json_ct), R"({"id":"com.apple.Safari"})"));
        CHECK(pin.status == 400 && sets.size() == 2);
        ctx.gsettings = nullptr;
        {   // gsettings failing with no session bus (quinced started outside a desktop session): a clear error, not a bare 500
            const char* saved = std::getenv("DBUS_SESSION_BUS_ADDRESS");
            const std::string keep = saved ? saved : "";
            unsetenv("DBUS_SESSION_BUS_ADDRESS");
            setenv("FAKE_GS_RC", "1", 1);
            pin = router.dispatch(req("POST", "/api/apps/pin", with(H, json_ct), R"({"id":"com.apple.Safari","pinned":true})"));
            CHECK(pin.status == 500 && nlohmann::json::parse(pin.body).at("error").get<std::string>().find("desktop session") != std::string::npos);
            unsetenv("FAKE_GS_RC");
            if (saved) setenv("DBUS_SESSION_BUS_ADDRESS", keep.c_str(), 1);
        }
    }
    return 0;
}

// P6 U1 (TD-51, L-04): a storage folder chosen in the picker, then Install, starts setup without
// a restart; Install while the picker is still open is refused with an error, never started
// beside it. Its own root: storage can only be chosen while vms, installers and tmp are empty.
static int storage_then_begin(const std::filesystem::path& base, const std::filesystem::path& fake_reims) {
    namespace fs = std::filesystem;
    const fs::path root_path = base / "root2";
    const std::string root = root_path.string();
    setenv(wsm::product::kRootEnvVar, root.c_str(), 1);
    fs::create_directories(base / "ui2");
    const std::string ui_dir = (base / "ui2").string();
    fs::create_directories(root_path / "cache" / "cargo" / "bin");
    fs::copy_file(fake_reims, root_path / "cache" / "cargo" / "bin" / "reims-ctl");

    wsm::runtime::Provisioner provisioner(root);
    wsm::runtime::RuntimeHost runtime(root);
    wsm::runtime::AppRegistry apps((root_path / "runtime/config/apps.json").string());
    std::mutex apps_mu;
    auto link = idle_link();
    wsm::runtime::AppInstaller installer(root, runtime, link, [] { return std::optional<wsm::runtime::GuestSsh>(); }, apps, apps_mu);
    wsm::runtime::WebDavServer share(wsm::core::webdav_port(), std::string(32, 'a'));
    const std::string share_off_file = root + "/runtime/config/share-off";
    std::atomic<int64_t> cli_keepalive_ms{0};
    wsm::runtime::JobRunner jobs;
    const fs::path picked = base / "picked";   // a new folder made in the picker
    fs::create_directories(picked);
    std::atomic<bool> picker_open{true};
    wsm::runtime::WsmdContext ctx{root, ui_dir, provisioner, runtime, share, link, share_off_file, cli_keepalive_ms, jobs,
                                  apps, apps_mu, installer, {},
                                  [](bool) { return true; }, [] { return false; },
                                  [] { return std::vector<uint16_t>{}; }, {},
                                  [&] { while (picker_open) std::this_thread::sleep_for(20ms); return picked.string(); }};
    ctx.free_bytes = [](const fs::path&) -> uint64_t { return 100000000000ull; };   // do not depend on the host disk
    CHECK(runtime.check_reims_ctl() != wsm::runtime::ReimsVersion::Missing);

    const std::string token(64, 'f');
    const std::string host = "127.0.0.1:" + std::to_string(wsm::product::kApiPort);
    wsm::http::ApiRouter router(token, wsm::core::api_port());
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
        std::this_thread::sleep_for(100ms);
    }
    CHECK(st.at("state") == "done" && st.at("result").at("ok") == true);
    CHECK(wsm::runtime::runtime_storage_path(root_path) == picked / "Quince-Runtime");   // FU-1: new setups
    // storage_then_begin_starts_setup: no restart in between.
    auto started = begin();
    CHECK(started.status == 200 && nlohmann::json::parse(started.body).at("ok") == true);
    CHECK(fs::exists(root_path / "runtime" / "config" / "license-acceptance.json"));
    router.dispatch(req("POST", "/api/setup/cancel", H, "{}"));   // the fake creates the VM: stop before its boot
    for (int i = 0; i < 600 && provisioner.busy(); ++i) std::this_thread::sleep_for(100ms);
    CHECK(!provisioner.busy());
    // No picker (the P1 default): cancelled, nothing changed.
    ctx.pick_folder = nullptr;
    return 0;
}

int main(int argc, char** argv) {
    if (argc < 2) { std::cerr << "usage: wsmac_wsmd_routes_tests <fake_reims_ctl>\n"; return 2; }
    const auto base = std::filesystem::temp_directory_path() / ("wsmac-routes-tests-" + std::to_string(getpid()));
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    int rc = run(base, argv[1]);
    if (rc == 0) rc = storage_then_begin(base, argv[1]);
    std::filesystem::remove_all(base, ec);
    if (rc == 0) std::cout << "wsmac_wsmd_routes_tests passed\n";
    return rc;
}
