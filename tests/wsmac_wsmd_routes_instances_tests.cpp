// The instances (P4) route group (wsmd_routes_instances.cpp), on real objects on a temp root: the
// WSMac checks P1 A5a moved here from wsmac_wsmd_routes_tests.cpp (Linux values), plus P4 R1's:
// the running and storage-move refusals on every route, the registry from REIMS_CTL_CONFIG_DIR,
// the export free-space check, SSH ports (the range and in-place instances) and an import whose
// registration fails. fake_reims_ctl stands in for reims-ctl (it lists sonoma, quince-default and
// the names in $REIMS_CTL_CONFIG_DIR/vms.toml); fake_qemu_img sits at the root's qemu-img path.
#include "wsm/api_router.hpp"
#include "wsm/app_installer.hpp"
#include "wsm/app_registry.hpp"
#include "wsm/guest_link.hpp"
#include "wsm/instance_archive.hpp"
#include "wsm/macos_profile.hpp"
#include "wsm/product.hpp"
#include "wsm/reims_registry.hpp"
#include "wsm/runtime_host.hpp"
#include "wsm/ssh_port.hpp"
#include "wsm/storage_move.hpp"
#include "wsm/vm_paths.hpp"
#include "wsm/vm_toml.hpp"
#include "wsm/wsmd_routes.hpp"

#include <sys/statvfs.h>
#include <unistd.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

using Headers = std::map<std::string, std::string>;
using wsm::http::HttpRequest;
using json = nlohmann::json;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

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

static std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

// The first port from `from` that no instance names and nothing on this host holds (the lanes may).
static int first_free(int from, const std::set<int>& used) {
    for (int p = from; p <= wsm::product::kSshRangeLast; ++p)
        if (!used.count(p) && wsm::runtime::tcp_port_free(p)) return p;
    return 0;
}

// A stopped instance's five files: qcow2 v3 headers (no backing file) for the disks.
static void make_vm(const fs::path& dir, const std::string& name, int ssh_port) {
    fs::create_directories(dir);
    const std::string qcow2 = std::string("QFI\xfb\0\0\0\3", 8) + std::string(504, '\0');
    std::ofstream(dir / "disk.qcow2", std::ios::binary) << qcow2 << "disk";
    std::ofstream(dir / "opencore.qcow2", std::ios::binary) << qcow2 << "oc";
    std::ofstream(dir / "OVMF_CODE.fd", std::ios::binary) << "code";
    std::ofstream(dir / "OVMF_VARS.fd", std::ios::binary) << "vars";
    std::ofstream(dir / "vm.toml") << "name = \"" << name << "\"\ncpus = 2\nmemory_mib = 4096\n[network]\nssh_port = " << ssh_port << "\n";
}

static int run(const fs::path& base, const fs::path& fake_reims, const fs::path& fake_qemu_img) {
    const fs::path root_path = base / "root";
    const std::string root = root_path.string();
    const fs::path home = base / "home";
    fs::create_directories(home / wsm::product::kShareName);
    setenv("HOME", home.c_str(), 1);
    setenv("XDG_CONFIG_HOME", (base / "config").c_str(), 1);
    setenv(wsm::product::kRootEnvVar, root.c_str(), 1);
    const fs::path rc = base / "rc";   // registry_from_env: quinced's isolated registry
    fs::create_directories(rc);
    setenv("REIMS_CTL_CONFIG_DIR", rc.c_str(), 1);
    const fs::path vms = root_path / "runtime" / "reims-ctl" / "vms";
    make_vm(vms / wsm::product::kVmName, wsm::product::kVmName, 54222);
    make_vm(vms / "sonoma", "sonoma", 54223);
    const auto sonoma_cfg = wsm::runtime::vm_paths(root_path, "sonoma")->config_dir();
    fs::create_directories(sonoma_cfg);
    std::ofstream(sonoma_cfg / "macos") << "sonoma\n";   // as setup records it (H1)
    const fs::path bin = root_path / "cache" / "cargo" / "bin";
    fs::create_directories(bin);
    fs::copy_file(fake_reims, bin / "reims-ctl");
    std::ofstream(bin / "calls.log") << "";
    const fs::path qbin = root_path / "runtime" / "reims-ctl" / "qemu" / "current" / "bin";   // tool_path's dev path
    fs::create_directories(qbin);
    fs::copy_file(fake_qemu_img, qbin / "qemu-img");
    const fs::path ui = base / "ui";
    fs::create_directories(ui);
    const std::string ui_dir = ui.string();

    wsm::runtime::Provisioner provisioner(root);
    wsm::runtime::RuntimeHost runtime(root);
    wsm::runtime::AppRegistry apps((root_path / "runtime/config/apps.json").string());
    std::mutex apps_mu;
    wsm::runtime::GuestLink link([] { return std::optional<wsm::runtime::GuestSsh>(); }, [](const wsm::runtime::GuestSsh&) { return 1; });
    wsm::runtime::AppInstaller installer(root, runtime, link, [] { return std::optional<wsm::runtime::GuestSsh>(); }, apps, apps_mu);
    wsm::runtime::WebDavServer share(wsm::core::webdav_port(), std::string(32, 'a'));
    const std::string share_off_file = root + "/runtime/config/share-off";
    std::atomic<int64_t> cli_keepalive_ms{0};
    wsm::runtime::JobRunner jobs;
    wsm::runtime::WsmdContext ctx{root, ui_dir, provisioner, runtime, share, link, share_off_file, cli_keepalive_ms, jobs,
                                  apps, apps_mu, installer};
    const std::string token(64, 'f');
    const std::string host = "127.0.0.1:" + std::to_string(wsm::product::kApiPort);
    wsm::http::ApiRouter router(token, wsm::core::api_port());
    wsm::runtime::register_wsmd_routes(router, ctx);
    const Headers H = {{"host", host}, {"authorization", "Bearer " + token}};
    const Headers json_ct = {{"content-type", "application/json"}};
    const auto post = [&](const std::string& path, const std::string& body) { return router.dispatch(req("POST", path, with(H, json_ct), body)); };
    const auto error_of = [](const wsm::http::HttpResponse& r) { return json::parse(r.body).value("error", ""); };
    const auto wait_for = [&](const wsm::http::HttpResponse& started) {
        json t;
        const auto id = json::parse(started.body).at("job").get<uint64_t>();
        for (int i = 0; i < 400; ++i) {
            t = json::parse(router.dispatch(req("GET", "/api/jobs?id=" + std::to_string(id), H)).body);
            if (t.at("state") != "running") break;
            std::this_thread::sleep_for(50ms);
        }
        return t;
    };
    const auto job_ok = [&](const wsm::http::HttpResponse& started) {
        if (started.status != 202) { std::cerr << "not started: " << started.status << " " << started.body << "\n"; return false; }
        const json t = wait_for(started);
        const bool ok = t.at("state") == "done" && t.at("result").value("ok", false);
        if (!ok) std::cerr << "job: " << t.dump() << "\n";
        return ok;
    };

    {   // P3 L1: instances from reims-ctl's list (the fake lists quince-default and sonoma), the default.
        std::ofstream(root_path / "runtime" / "config" / "runtime-ready.json") << "{}";   // the default is set up
        auto list = router.dispatch(req("GET", "/api/instances", H));
        CHECK(list.status == 200);
        const auto l = json::parse(list.body);
        CHECK(l.at("default") == "quince-default" && l.at("instances").size() == 2);
        bool saw_default = false, saw_sonoma = false;
        for (const auto& i : l.at("instances")) {
            std::set<std::string> keys;   // P4 V2: beta.1's keys plus graphics, nothing else
            for (const auto& [k, v] : i.items()) keys.insert(k);
            CHECK(keys == std::set<std::string>({"name", "state", "macos", "macos_name", "macos_version", "ready", "graphics"}));
            if (i.at("name") == "quince-default")
                saw_default = i.at("state") == "stopped" && i.at("ready") == true && i.at("macos") == "tahoe"
                              && i.at("macos_name") == "macOS Tahoe" && i.at("macos_version") == 26   // P6 U2
                              && i.value("graphics", "") == "reims-vgpu";   // P4 V2: reims Metal (no quince.conf: reims-vgpu)
            if (i.at("name") == "sonoma")   // recorded "sonoma" above (H1)
                saw_sonoma = i.at("state") == "stopped" && i.at("ready") == false
                             && i.at("macos_name") == "macOS Sonoma" && i.at("macos_version") == 14
                             && i.value("graphics", "") == "vmware-svga";   // P4 V2: the fallback display
        }
        CHECK(saw_default && saw_sonoma);
        auto set_default = [&](const std::string& body) { return post("/api/instances/default", body); };
        CHECK(set_default(R"({"name":"nope"})").status == 404);
        CHECK(set_default(R"({"name":"Bad"})").status == 400);
        const auto pid_file = vms / wsm::product::kVmName / "qemu.pid";
        std::ofstream(pid_file) << getpid();
        CHECK(set_default(R"({"name":"sonoma"})").status == 409);
        CHECK(wsm::runtime::default_instance(root_path) == "quince-default");
        fs::remove(pid_file);
        // L-319 (apps_follow_instance): each instance has its own app list, and the library follows the selected instance.
        const auto save_list = [](const fs::path& file, const char* id) {
            wsm::runtime::AppRegistry list(file.string());
            wsm::runtime::AppBundleInfo a;
            a.id = id;
            list.upsert(a);
            return list.save();
        };
        CHECK(save_list(sonoma_cfg / "apps.json", "com.a"));
        CHECK(save_list(root_path / "runtime" / "config" / "apps.json", "com.example.tahoe"));
        const auto library = [&] { return router.dispatch(req("GET", "/api/apps", H)).body; };
        CHECK(set_default(R"({"name":"sonoma"})").status == 200);
        CHECK(wsm::runtime::default_instance(root_path) == "sonoma" && runtime.current().name == "sonoma");
        CHECK(library().find("com.a") != std::string::npos && library().find("com.example.tahoe") == std::string::npos);
        CHECK(set_default(R"({"name":"quince-default"})").status == 200);
        CHECK(library().find("com.example.tahoe") != std::string::npos && library().find("\"com.a\"") == std::string::npos);
    }
    {   // P3 L2: unregister and export refuse at once; nothing is deleted or written.
        const auto pid_file = vms / "sonoma" / "qemu.pid";
        std::ofstream(pid_file) << getpid();
        auto running = post("/api/instances/unregister", R"({"name":"sonoma"})");
        CHECK(running.status == 409 && error_of(running) == "Stop sonoma first.");
        fs::remove(pid_file);
        auto def = post("/api/instances/unregister", R"({"name":"quince-default"})");   // unregister_default_refused
        CHECK(def.status == 409 && error_of(def) == "Set another default first.");
        CHECK(post("/api/instances/unregister", R"({"name":"nope"})").status == 404);
        CHECK(fs::exists(vms / "sonoma" / "vm.toml"));
        const auto existing = base / "exists.tar";
        std::ofstream(existing) << "x";
        auto exp = post("/api/instances/export", json{{"name", "sonoma"}, {"file", existing.string()}}.dump());
        CHECK(exp.status == 409 && error_of(exp) == "The file already exists.");
        CHECK(post("/api/instances/export", R"({"name":"sonoma","file":"relative.tar"})").status == 400);
        CHECK(post("/api/instances/export", json{{"name", "sonoma"}, {"file", (base / "a\"b.tar").string()}}.dump()).status == 400);
        CHECK(post("/api/instances/import", json{{"name", "sonoma"}, {"file", (base / "x.tar").string()}}.dump()).status == 409);   // name taken
        CHECK(post("/api/instances/import-in-place", json{{"name", "new-1"}, {"dir", (base / "no-such-dir").string()}}.dump()).status == 400);
    }
    {   // instance_routes_refuse_running: quince-default runs; no file, registry or tool call changes.
        const auto pid_file = vms / wsm::product::kVmName / "qemu.pid";
        std::ofstream(pid_file) << getpid();
        const std::string registry_before = slurp(rc / "vms.toml"), calls_before = slurp(bin / "calls.log");
        const auto e_tar = base / "e.tar";
        for (const auto& [path, body] : std::vector<std::pair<std::string, std::string>>{
                 {"/api/instances/export", json{{"name", "quince-default"}, {"file", e_tar.string()}}.dump()},
                 {"/api/instances/clone", R"({"name":"quince-default","new_name":"c-1"})"},
                 {"/api/instances/snapshot", R"({"name":"quince-default","snapshot":"s","action":"create"})"},
                 {"/api/instances/snapshot", R"({"name":"quince-default","snapshot":"s","action":"restore"})"},
                 {"/api/instances/snapshot", R"({"name":"quince-default","snapshot":"s","action":"delete"})"},
                 {"/api/instances/unregister", R"({"name":"quince-default"})"}}) {
            const auto r = post(path, body);
            if (r.status != 409) std::cerr << path << ": " << r.status << " " << r.body << "\n";
            CHECK(r.status == 409 && error_of(r) == "Stop quince-default first.");
        }
        CHECK(!fs::exists(e_tar) && slurp(rc / "vms.toml") == registry_before && slurp(bin / "calls.log") == calls_before);
        CHECK(!fs::exists(qbin / "qemu-img.log"));
        fs::remove(pid_file);
    }
    {   // instance_routes_refuse_move (M1, J13): every mutating route, and export, waits for a storage move.
        const auto journal = wsm::runtime::move_journal_path(root_path);
        fs::create_directories(journal.parent_path());
        std::ofstream(journal) << R"({"state":"copying","to":"/x/Quince-Runtime","src":[],"files":[],"dirs":[]})";
        const std::string registry_before = slurp(rc / "vms.toml");
        for (const auto& [path, body] : std::vector<std::pair<std::string, std::string>>{
                 {"/api/instances/unregister", R"({"name":"sonoma"})"},
                 {"/api/instances/import", R"({"name":"new-1","file":"/x.tar"})"},
                 {"/api/instances/import-in-place", R"({"name":"new-1","dir":"/x"})"},
                 {"/api/instances/default", R"({"name":"sonoma"})"},
                 {"/api/instances/export", json{{"name", "sonoma"}, {"file", (base / "m.tar").string()}}.dump()},
                 {"/api/instances/snapshot", R"({"name":"sonoma","snapshot":"s","action":"create"})"},
                 {"/api/instances/clone", R"({"name":"sonoma","new_name":"c-1"})"}}) {
            const auto blocked = post(path, body);
            if (blocked.status != 409) std::cerr << path << ": " << blocked.status << " " << blocked.body << "\n";
            CHECK(blocked.status == 409 && error_of(blocked) == wsm::runtime::kMoveUnfinished);
        }
        const auto snaps = router.dispatch(req("GET", "/api/instances/snapshots?name=sonoma", H));
        CHECK(snaps.status == 409 && error_of(snaps) == wsm::runtime::kMoveUnfinished);
        CHECK(slurp(rc / "vms.toml") == registry_before);
        fs::remove(journal);
        CHECK(wsm::runtime::default_instance(root_path) == "quince-default" && !fs::exists(qbin / "qemu-img.log"));
    }
    {   // P4 V1: snapshot checks answer at once; a running instance is never touched.
        std::vector<std::string> calls;
        ctx.qemu_img = [&](const std::string& args, std::string& out) { calls.push_back(args); out.clear(); return 0; };
        const auto snap = [&](const std::string& body) { return post("/api/instances/snapshot", body); };
        CHECK(snap(R"({"name":"quince-default","snapshot":"Bad Name","action":"create"})").status == 400);
        CHECK(snap(R"({"name":"quince-default","snapshot":"clean","action":"drop"})").status == 400);
        CHECK(snap(R"({"name":"nope-1","snapshot":"clean","action":"create"})").status == 404);
        CHECK(router.dispatch(req("GET", "/api/instances/snapshots?name=Bad", H)).status == 400);
        const auto pid_file = vms / wsm::product::kVmName / "qemu.pid";
        std::ofstream(pid_file) << getpid();   // a live process stands in for its QEMU
        const auto busy = snap(R"({"name":"quince-default","snapshot":"clean","action":"create"})");
        CHECK(busy.status == 409 && busy.body.find("Stop quince-default first.") != std::string::npos);   // snapshot_refused_while_running
        CHECK(router.dispatch(req("GET", "/api/instances/snapshots?name=quince-default", H)).status == 409);
        // P4 V2: a clone is refused while its source runs, for a bad or taken name, or an unknown source.
        const auto clone = [&](const std::string& body) { return post("/api/instances/clone", body); };
        CHECK(clone(R"({"name":"quince-default","new_name":"clone-1"})").status == 409);   // running
        CHECK(clone(R"({"name":"quince-default","new_name":"Bad"})").status == 400);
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
        const bool snap_refused = in_setup(snap(R"({"name":"quince-default","snapshot":"clean","action":"restore"})"));
        const bool clone_refused = in_setup(clone(R"({"name":"quince-default","new_name":"clone-2"})"));
        const bool export_refused = in_setup(post("/api/instances/export", json{{"name", "quince-default"}, {"file", (base / "setup.tar").string()}}.dump()));
        const bool unregister_refused = in_setup(post("/api/instances/unregister", R"({"name":"quince-default"})"));
        const bool list_refused = in_setup(router.dispatch(req("GET", "/api/instances/snapshots?name=quince-default", H)));   // final review M7
        fs::remove(setup_mark);
        CHECK(snap_refused && clone_refused && export_refused && unregister_refused && list_refused && calls.empty());
        auto listed = json::parse(router.dispatch(req("GET", "/api/instances/snapshots?name=quince-default", H)).body);
        CHECK(listed.at("ok") == true && listed.at("snapshots").empty() && calls.size() == 1 && calls[0].rfind("snapshot -l ", 0) == 0);
        const auto taken = clone(R"({"name":"quince-default","new_name":"sonoma"})");   // reims-ctl lists sonoma
        CHECK(taken.status == 409 && taken.body.find("An instance named sonoma exists.") != std::string::npos);
        // Security review L3: the instance carries the maintenance marker while its job runs (so
        // ensure_running refuses meanwhile), and not after.
        const auto marker = runtime.current().maintenance_running();
        bool marked = false;
        ctx.qemu_img = [&](const std::string&, std::string& out) { marked = fs::exists(marker); out.clear(); return 0; };
        const auto made = wait_for(snap(R"({"name":"quince-default","snapshot":"clean","action":"create"})"));
        CHECK(made.at("state") == "done" && marked && !fs::exists(marker));
        ctx.qemu_img = nullptr;
    }
    {   // export_free_space: a disk whose allocated size (qemu-img info actual-size) is 2 TiB doesn't fit.
        const auto disk = vms / "sonoma" / "disk.qcow2";
        const std::string kept = slurp(disk);
        fs::resize_file(disk, 2ull << 40);   // sparse: the fake reports the file size
        const auto r = post("/api/instances/export", json{{"name", "sonoma"}, {"file", (base / "big.tar").string()}}.dump());
        CHECK(r.status == 409 && error_of(r).rfind("Not enough free space in " + base.string() + ": ", 0) == 0);
        const auto c = post("/api/instances/clone", R"({"name":"sonoma","new_name":"c-big"})");
        CHECK(c.status == 409 && error_of(c).rfind("Not enough free space in " + vms.string() + ": ", 0) == 0);
        // I2: export stages the compacted disk beside the tar, so it needs 2 x actual + 1 GiB. A disk of
        // half the free space fits a clone (actual + 1 GiB) but not an export.
        struct statvfs v{};
        CHECK(::statvfs(base.c_str(), &v) == 0);
        const uint64_t half = static_cast<uint64_t>(v.f_bavail) * v.f_frsize / 2;
        // A stand-in qemu-img that reports that size and copies nothing, should free space grow meanwhile.
        ctx.qemu_img = [half](const std::string& args, std::string& out) {
            out = "{\"actual-size\": " + std::to_string(half) + "}";
            return args.rfind("info ", 0) == 0 ? 0 : 1;
        };
        const auto r2 = post("/api/instances/export", json{{"name", "sonoma"}, {"file", (base / "big.tar").string()}}.dump());
        if (r2.status == 202) wait_for(r2);
        ctx.qemu_img = nullptr;
        const uint64_t need = 2 * half + (1ull << 30), gb = 1000000000ull;
        CHECK(r2.status == 409 && error_of(r2).find(": " + std::to_string((need + gb - 1) / gb) + " GB needed, ") != std::string::npos);
        std::ofstream(disk, std::ios::binary | std::ios::trunc) << kept;
        CHECK(!fs::exists(base / "big.tar") && !fs::exists(vms / "c-big"));
    }
    {   // L-406: the copy is flattened, so a small overlay over a 2 TiB backing image doesn't fit either.
        const auto disk = vms / "sonoma" / "disk.qcow2", backing = base / "l406-base.qcow2";
        { std::ofstream(backing, std::ios::binary); }
        fs::resize_file(backing, 2ull << 40);   // sparse: the fake reports the file size
        std::ofstream(disk.string() + ".backing") << backing.string() << "\n";
        const auto r = post("/api/instances/export", json{{"name", "sonoma"}, {"file", (base / "ovl.tar").string()}}.dump());
        CHECK(r.status == 409 && error_of(r).rfind("Not enough free space in " + base.string() + ": ", 0) == 0);
        const auto c = post("/api/instances/clone", R"({"name":"sonoma","new_name":"c-ovl"})");
        CHECK(c.status == 409 && error_of(c).rfind("Not enough free space in " + vms.string() + ": ", 0) == 0);
        CHECK(slurp(qbin / "qemu-img.log").find("info --backing-chain --output=json " + disk.string()) != std::string::npos);
        fs::remove(disk.string() + ".backing");
        fs::remove(backing);
        // A warning line (stderr is merged) holding [ and { before the JSON: the chain is still read.
        struct statvfs v{};
        CHECK(::statvfs(base.c_str(), &v) == 0);
        const uint64_t half = static_cast<uint64_t>(v.f_bavail) * v.f_frsize / 2;
        ctx.qemu_img = [half](const std::string& args, std::string& out) {
            out = "qemu-img: warning: [x] {y} is deprecated\n[{\"actual-size\": 4096}, {\"actual-size\": " + std::to_string(half) + "}]\n";
            return args.rfind("info ", 0) == 0 ? 0 : 1;
        };
        const auto w = post("/api/instances/export", json{{"name", "sonoma"}, {"file", (base / "ovl.tar").string()}}.dump());
        if (w.status == 202) wait_for(w);
        ctx.qemu_img = nullptr;
        const uint64_t need = 2 * (4096 + half) + (1ull << 30), gb = 1000000000ull;
        CHECK(w.status == 409 && error_of(w).find(": " + std::to_string((need + gb - 1) / gb) + " GB needed, ") != std::string::npos);
        CHECK(!fs::exists(base / "ovl.tar") && !fs::exists(vms / "c-ovl"));
    }
    // An export through the production qemu-img path (fake_qemu_img at the root's dev path).
    const auto e_tar = base / "e.tar";
    CHECK(job_ok(post("/api/instances/export", json{{"name", "quince-default"}, {"file", e_tar.string()}}.dump())));
    CHECK(fs::exists(e_tar) && slurp(qbin / "qemu-img.log").find("convert -c -O qcow2 " + (vms / wsm::product::kVmName / "disk.qcow2").string()) != std::string::npos);
    {   // M7 (A1 review): an import whose registration fails leaves none of its files behind.
        setenv("REIMS_CTL_CONFIG_DIR", (base / "no-such-rc").c_str(), 1);   // register_vm can't write there
        const auto r = post("/api/instances/import", json{{"name", "imp-bad"}, {"file", e_tar.string()}}.dump());
        CHECK(r.status == 202 && wait_for(r).at("result").value("ok", true) == false);
        setenv("REIMS_CTL_CONFIG_DIR", rc.c_str(), 1);
        const auto bad = wsm::runtime::vm_paths(root_path, "imp-bad");
        CHECK(!fs::exists(bad->vm_dir()) && !fs::exists(bad->config_dir()));   // I1: no empty config folder either
        // In place: the registration fails; the user's files stay, Quince's folder goes.
        const fs::path user_dir = base / "user-dir";
        make_vm(user_dir, "inp-bad", 54300);
        setenv("REIMS_CTL_CONFIG_DIR", (base / "no-such-rc").c_str(), 1);
        const auto p = post("/api/instances/import-in-place", json{{"name", "inp-bad"}, {"dir", user_dir.string()}}.dump());
        CHECK(p.status == 202 && wait_for(p).at("result").value("ok", true) == false);
        setenv("REIMS_CTL_CONFIG_DIR", rc.c_str(), 1);
        CHECK(fs::exists(user_dir / "vm.toml") && fs::exists(user_dir / "disk.qcow2") && fs::exists(user_dir / "OVMF_VARS.fd"));
        CHECK(!fs::exists(wsm::runtime::vm_paths(root_path, "inp-bad")->config_dir()));
    }
    {   // M1, M2, M4: bad paths and names answer 400 before a job.
        CHECK(post("/api/instances/export", json{{"name", "sonoma"}, {"file", (base / "a\nb.tar").string()}}.dump()).status == 400);
        CHECK(post("/api/instances/export", json{{"name", "sonoma"}, {"file", (base / "a\x7f.tar").string()}}.dump()).status == 400);
        // Final review M1: register_vm refuses a ', so a path holding one is refused before any job.
        const fs::path quoted = base / "it's";
        make_vm(quoted, "inp-q", 54301);
        CHECK(post("/api/instances/import-in-place", json{{"name", "inp-q"}, {"dir", quoted.string()}}.dump()).status == 400);
        CHECK(post("/api/instances/export", json{{"name", "sonoma"}, {"file", (base / "it's.tar").string()}}.dump()).status == 400);
        CHECK(post("/api/instances/import", json{{"name", "imp-x"}, {"file", e_tar.string()}, {"dir", "rel/dir"}}.dump()).status == 400);
        CHECK(post("/api/instances/import", json{{"name", "imp-x"}, {"file", e_tar.string()}, {"dir", (vms / "sonoma").string()}}.dump()).status == 400);
        CHECK(post("/api/instances/import", json{{"name", "imp-x"}, {"file", e_tar.string()}, {"dir", (vms / "imp-y").string()}}.dump()).status == 400);
        const fs::path host_only = base / "host-only";
        fs::create_directories(host_only);
        std::ofstream(host_only / "vm.toml") << "hostname = \"inp-x\"\n";
        CHECK(post("/api/instances/import-in-place", json{{"name", "inp-x"}, {"dir", host_only.string()}}.dump()).status == 400);
        CHECK(!fs::exists(vms / "imp-x") && !fs::exists(vms / "imp-y"));
    }
    int imp_port = 0;
    {   // ssh_port_range: the instances name 54222 and 54223, so an import takes the next free one (54224 on a quiet host).
        CHECK(job_ok(post("/api/instances/import", json{{"name", "imp-1"}, {"file", e_tar.string()}}.dump())));
        const auto t = wsm::runtime::read_vm_toml(vms / "imp-1" / "vm.toml");
        CHECK(t && t->ssh_port == first_free(54224, {}) && t->ssh_port >= 54224);
        imp_port = t->ssh_port;
        CHECK(slurp(rc / "vms.toml").find("name = \"imp-1\"") != std::string::npos);
        CHECK(wsm::runtime::recorded_macos(*wsm::runtime::vm_paths(root_path, "imp-1")) == "tahoe");
    }
    {   // registry_from_env: an import in place appends to $REIMS_CTL_CONFIG_DIR/vms.toml only.
        // ssh_port_skips_in_place: its vm.toml names the next free port, which the next import then skips.
        const int in_place_port = first_free(imp_port + 1, {});
        const fs::path dir = base / "in-place";
        make_vm(dir, "inp-1", in_place_port);
        CHECK(job_ok(post("/api/instances/import-in-place", json{{"name", "inp-1"}, {"dir", dir.string()}}.dump())));
        CHECK(slurp(rc / "vms.toml").find("dir = '" + dir.string() + "'") != std::string::npos);
        CHECK(!fs::exists(base / "config" / "reims-ctl" / "vms.toml") && !fs::exists(home / ".config" / "reims-ctl"));
        CHECK(job_ok(post("/api/instances/import", json{{"name", "imp-2"}, {"file", e_tar.string()}}.dump())));
        const auto t = wsm::runtime::read_vm_toml(vms / "imp-2" / "vm.toml");
        CHECK(t && t->ssh_port == first_free(imp_port + 1, {in_place_port}) && t->ssh_port != in_place_port);
    }
    {   // A clone through the production path: its own folder, a new port, registered.
        CHECK(job_ok(post("/api/instances/clone", R"({"name":"quince-default","new_name":"cl-1"})")));
        CHECK(fs::exists(vms / "cl-1" / "disk.qcow2") && slurp(rc / "vms.toml").find("name = \"cl-1\"") != std::string::npos);
        const auto l = json::parse(router.dispatch(req("GET", "/api/instances", H)).body);
        CHECK(l.at("instances").size() == 6);   // quince-default, sonoma, imp-1, inp-1, imp-2, cl-1
        for (const auto& i : l.at("instances"))   // P4 V2: the clone of a Tahoe instance keeps reims Metal
            if (i.at("name") == "cl-1") CHECK(i.value("graphics", "") == "reims-vgpu");
    }
    {   // Final review I1: an in-place import without wsmac-instance.json keeps the macos record seeded before it.
        const fs::path dir = base / "in-place-seq";
        make_vm(dir, "inp-seq", 54400);
        const auto seq = *wsm::runtime::vm_paths(root_path, "inp-seq");
        fs::create_directories(seq.config_dir());
        std::ofstream(seq.config_dir() / "macos") << "sequoia\n";
        CHECK(job_ok(post("/api/instances/import-in-place", json{{"name", "inp-seq"}, {"dir", dir.string()}}.dump())));
        CHECK(wsm::runtime::recorded_macos(seq) == "sequoia");
        // Parked V2 tests: /api/instances graphics for Sequoia, an unknown macOS, and [runtime] graphics = vmware-svga.
        const auto graphics_of = [&](const std::string& name) {
            const json l = json::parse(router.dispatch(req("GET", "/api/instances", H)).body);
            for (const auto& i : l.at("instances"))
                if (i.at("name") == name) return i.value("graphics", "") + "/" + i.value("macos", "");
            return std::string("missing");
        };
        CHECK(graphics_of("inp-seq") == "vmware-svga/sequoia");
        CHECK(graphics_of("inp-1") == "vmware-svga/unknown");   // in place, no record
        CHECK(graphics_of("quince-default") == "reims-vgpu/tahoe");
        fs::create_directories(base / "config" / "quince");
        std::ofstream(base / "config" / "quince" / "quince.conf") << "[runtime]\ngraphics = vmware-svga\n";
        CHECK(graphics_of("quince-default") == "vmware-svga/tahoe");
        fs::remove(base / "config" / "quince" / "quince.conf");
    }
    {   // L-810 (P8 smoke): an instance in place outside vms/ is found in its own folder, not vms/<name>.
        const fs::path dir = base / "in-place";
        const auto inp = *wsm::runtime::vm_paths(root_path, "inp-1");
        CHECK(inp.vm_dir() == dir && !fs::exists(vms / "inp-1"));
        std::string err;
        wsm::runtime::RuntimeHost host(root);
        CHECK(host.select(inp, err) && host.status().state != wsm::runtime::RtState::NotInstalled);
        wsm::runtime::set_active_instance(wsm::product::kVmName);   // select set it for this process
        std::ofstream(dir / "qemu.pid") << getpid() << "\n";   // live: the one-VM rule sees it
        CHECK(wsm::runtime::running_instance(root_path) == std::optional<std::string>("inp-1"));
        fs::remove(dir / "qemu.pid");
        // I2: a tar imported into another folder reads as installed there too.
        const fs::path custom = base / "custom" / "imp-c";
        CHECK(job_ok(post("/api/instances/import", json{{"name", "imp-c"}, {"file", e_tar.string()}, {"dir", custom.string()}}.dump())));
        const auto impc = *wsm::runtime::vm_paths(root_path, "imp-c");
        CHECK(impc.vm_dir() == custom && fs::exists(custom / "vm.toml") && !fs::exists(vms / "imp-c"));
        // Z1 re-smoke: the SSH port of an instance outside vms/ comes from its own vm.toml, not the default.
        CHECK(wsm::runtime::runtime_vm_toml_path(root_path.string(), "imp-c") == (custom / "vm.toml").string());
        CHECK(wsm::runtime::runtime_ssh_port(root_path.string(), "imp-c") == wsm::runtime::read_vm_toml(custom / "vm.toml")->ssh_port);
        CHECK(host.select(impc, err) && host.status().state != wsm::runtime::RtState::NotInstalled);
        wsm::runtime::set_active_instance(wsm::product::kVmName);
        // I2: when Quince's record and reims-ctl's registry disagree, instance jobs and the start are refused.
        CHECK(wsm::runtime::record_instance_dir(inp, base / "not-this", err));
        const auto snap = post("/api/instances/snapshot", R"({"name":"inp-1","snapshot":"s1","action":"create"})");
        CHECK(snap.status == 202 && wait_for(snap).at("result").value("error", "").find("Quince recorded") != std::string::npos);
        CHECK(host.select(inp, err) && !host.ensure_running(err) && err.find("Quince recorded") != std::string::npos);
        wsm::runtime::set_active_instance(wsm::product::kVmName);
        CHECK(wsm::runtime::record_instance_dir(inp, dir, err));
        // Unregister every registered instance: reims-ctl then saves "vm = []", and the next import in
        // place must still register (it failed with "duplicate key").
        for (const auto& [name, d] : wsm::runtime::registry_vms(rc / "vms.toml"))
            CHECK(job_ok(post("/api/instances/unregister", json{{"name", name}}.dump())));
        CHECK(slurp(rc / "vms.toml") == "vm = []\n");
        // In place: --keep-files, so the user's files stay; the tar import's folder goes with it.
        CHECK(slurp(bin / "calls.log").find("delete inp-1 --keep-files --yes\n") != std::string::npos && fs::exists(dir / "vm.toml"));
        CHECK(slurp(bin / "calls.log").find("delete imp-c --yes\n") != std::string::npos && !fs::exists(custom));
        CHECK(!fs::exists(wsm::runtime::instance_dir_mark(impc)) && !fs::exists(wsm::runtime::instance_dir_mark(inp)));
        CHECK(job_ok(post("/api/instances/import-in-place", json{{"name", "inp-1"}, {"dir", dir.string()}}.dump())));
        CHECK(wsm::runtime::vm_paths(root_path, "inp-1")->vm_dir() == dir);
        // Follow-up 1: a folder record left by a crash never becomes a new import's folder.
        const auto impd = *wsm::runtime::vm_paths(root_path, "imp-d");
        CHECK(wsm::runtime::record_instance_dir(impd, base / "stale", err));
        CHECK(job_ok(post("/api/instances/import", json{{"name", "imp-d"}, {"file", e_tar.string()}}.dump())));
        CHECK(impd.vm_dir() == vms / "imp-d" && fs::exists(vms / "imp-d" / "vm.toml") && !fs::exists(wsm::runtime::instance_dir_mark(impd)));
        // Follow-up 3: a registration reims-ctl doesn't list, whose rollback can't be written, says so.
        if (::getuid() != 0) {
            std::ofstream(bin / "list-locks") << "inp-lk\n";
            const fs::path lk = base / "in-place-lk";
            make_vm(lk, "inp-lk", 54401);
            const auto r = post("/api/instances/import-in-place", json{{"name", "inp-lk"}, {"dir", lk.string()}}.dump());
            const std::string why = r.status == 202 ? wait_for(r).at("result").value("error", "") : "";
            fs::permissions(rc, fs::perms::owner_all);
            fs::remove(bin / "list-locks");
            CHECK(why.find("reims-ctl didn't accept") != std::string::npos && why.find("Its entry for inp-lk is still there.") != std::string::npos);
        }
        // P4 T2 Step 2: in a root whose instances all live outside vms/, vms/ doesn't exist yet. The
        // clone's free-space check counted that as 0 GB free; it is the free space of the folder above.
        fs::rename(vms, base / "vms-away");
        const auto c = post("/api/instances/clone", R"({"name":"inp-1","new_name":"cl-2"})");
        CHECK(c.status == 202 && wait_for(c).at("result").value("ok", false) && fs::exists(vms / "cl-2" / "disk.qcow2"));
    }
    return 0;
}

int main(int argc, char** argv) {
    if (argc < 3) { std::cerr << "usage: wsmac_wsmd_routes_instances_tests <fake_reims_ctl> <fake_qemu_img>\n"; return 2; }
    const auto base = fs::temp_directory_path() / ("wsmac-routes-instances-tests-" + std::to_string(getpid()));
    std::error_code ec;
    fs::remove_all(base, ec);
    const int rc = run(base, argv[1], argv[2]);
    fs::remove_all(base, ec);
    if (rc == 0) std::cout << "wsmac_wsmd_routes_instances_tests passed\n";
    return rc;
}
