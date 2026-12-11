// The instances (P4) route group's checks, moved unchanged from wsmac_wsmd_routes_tests.cpp by P1 A5a (its routes
// moved to src/wsm-runtime/src/wsmd_routes_instances.cpp). Not built: in QUINCE_TESTS_NOT_PORTED until
// P4 builds the group. The blocks ran inside that file's run(): they use its fixture (root_path,
// root, router, ctx, H, json_ct, text_ct, host, token, runtime, provisioner, installer, jobs,
// req, with); P4 gives this file the same fixture, on WsmdContext as it is then.
// Their Windows values (USERPROFILE, GetCurrentProcessId, Sleep, C:\ paths) are ported with them.
#include "wsm/api_router.hpp"
#include "wsm/wsmd_routes.hpp"
#include "wsm/storage_move.hpp"
#include "wsm/vm_paths.hpp"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

static int run_instances_checks(/* the run() fixture of wsmac_wsmd_routes_tests.cpp */) {
    namespace fs = std::filesystem;
    {   // alpha integration (storage and disk routes): not guest-reachable.
        const Headers guest = {{"host", "10.0.2.2:" + std::to_string(wsm::product::kApiPort)},
                               {"authorization", "Bearer " + token}, {"content-type", "application/json"}};
        for (const char* p : {"/api/settings/storage", "/api/settings/disk"})
            CHECK(router.dispatch(req("GET", p, guest)).status == 403);
        for (const char* p : {"/api/settings/storage/move", "/api/settings/storage/move/resume",
                              "/api/settings/storage/move/rollback", "/api/settings/storage/cleanup", "/api/settings/disk"})
            CHECK(router.dispatch(req("POST", p, guest, "{}")).status == 403);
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
    {   // Dynamic resources M4 (storage, move journal and disk part; jobs/cancel, system/storage,
        // resources and maxDiskSize stay in the core test). P3 D1 takes the move-journal checks.
        const auto post = [&](const std::string& path, const std::string& body) { return router.dispatch(req("POST", path, with(H, json_ct), body)); };
        const auto error_of = [](const wsm::http::HttpResponse& r) { return nlohmann::json::parse(r.body).value("error", ""); };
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
        CHECK(post("/api/settings/disk", R"({"size_gib":"160"})").status == 400);
        CHECK(post("/api/settings/disk", R"({"size_gib":160,"restart":"yes"})").status == 400);
        CHECK(error_of(post("/api/settings/disk", R"({"size_gib":100})")).find("smaller") != std::string::npos);
        std::ofstream(pid_file) << GetCurrentProcessId();
        CHECK(post("/api/settings/disk", R"({"size_gib":160})").status == 409);
        fs::remove(pid_file);
        fs::remove(disk);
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
    return 0;
}
