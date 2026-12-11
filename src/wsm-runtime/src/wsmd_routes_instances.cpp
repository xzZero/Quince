// quinced's instances route group (P4): instances, snapshots, clone, storage, disk and compact.
// Moved verbatim from wsmd_routes.cpp by P1 A5a; not built until P4.
// P4 brings back in WsmdContext: qemu_img (beta.1: the instance import tests). It uses core
// helpers of wsmd_routes.cpp (serial_job, fixed_kind, busy_response, http_response,
// follow_instance_apps, pick_storage_folder -> ctx.pick_folder), which P4 shares.
//
// Deferred storage-move guard (ruling 8): P1 removed every move_block_reason() call from the core
// group, because no P1 route can start a storage move. P3 D1 restores them when it builds
// storage_move.cpp, at these four core sites of wsmd_routes.cpp:
//   1. POST /api/setup/begin: 409 with move_block_reason() before anything else;
//   2. POST /api/vm/start: the same, before the job starts;
//   3. POST /api/settings/resources: move_wait() before the job;
//   4. POST /api/settings/gpu: move_wait() before the checks.
// move_wait (below, beside known) is the helper those two settings routes used.
#include "wsm/wsmd_routes.hpp"
#include "wsm/instance_archive.hpp"
#include "wsm/instance_snapshot.hpp"
#include "wsm/storage_move.hpp"

namespace wsm::runtime {
namespace {

// Security review DL1: setup stops and starts QEMU itself, past the maintenance marker, so no
// instance job runs while it does (its marker can name another instance than vm: setup's own).
bool setup_busy(WsmdContext& ctx, const VmPaths& vm) {
    std::error_code ec;
    return ctx.provisioner.busy() || std::filesystem::exists(vm.setup_running(), ec);
}

// Security review L3: while a snapshot, restore, clone or export job works on an instance's disk
// (or unregister deletes it), its maintenance marker makes RuntimeHost::ensure_running refuse to
// start it. RuntimeHost writes it under its start lock (DL2). wsmacd removes markers left by a
// crash at its next start.
struct MaintenanceMark {
    wsm::runtime::RuntimeHost& runtime;
    VmPaths vm;
    MaintenanceMark(wsm::runtime::RuntimeHost& rt, const VmPaths& v) : runtime(rt), vm(v) { runtime.set_maintenance(vm, true); }
    ~MaintenanceMark() { runtime.set_maintenance(vm, false); }
    bool ok() const { std::error_code ec; return std::filesystem::exists(vm.maintenance_running(), ec); }
};

// Marks vm and checks again, now under the mark, that it is not running and setup is not running
// (the request's own checks were before the job). An error JSON, or nullopt to go on.
std::optional<json> start_instance_job(WsmdContext& ctx, const VmPaths& vm, const MaintenanceMark& mark) {
    if (!mark.ok()) return json{{"ok", false}, {"error", "WSMac couldn't mark " + vm.name + " as busy."}};
    if (setup_busy(ctx, vm)) return json{{"ok", false}, {"error", "macOS is still being set up."}};
    if (wsm::runtime::running_instance(ctx.root) == vm.name) return json{{"ok", false}, {"error", "Stop " + vm.name + " first."}};
    return std::nullopt;
}

} // namespace

void register_instance_routes(wsm::http::ApiRouter& r, WsmdContext& ctx) {
    // P3 L1: instances are the VMs in WSMac's reims-ctl registry; the default one is named in
    // runtime\config\default-instance.
    r.add({"GET", "/api/instances", [&ctx](const HttpRequest& req, const json& j) {
        const auto failed = http_response(500, "Internal Server Error",
                                          json{{"ok", false}, {"error", "WSMac couldn't list the macOS instances."}}.dump());
        std::string out;
        if (!ctx.runtime.list_vms(out)) return failed;
        const auto at = out.find('[');   // reims-ctl may print notes before its JSON
        const json list = at == std::string::npos ? json() : json::parse(out.substr(at), nullptr, false);
        if (!list.is_array()) return failed;
        json items = json::array();
        for (const auto& v : list) {
            if (!v.is_object() || !v.contains("name") || !v["name"].is_string()) continue;
            const auto vm = wsm::runtime::vm_paths(ctx.root, v["name"].get<std::string>());
            if (!vm) continue;   // not a name WSMac gives
            const std::string macos = wsm::runtime::instance_macos(*vm);   // recorded by setup or import (H1, L-320)
            const std::string state = v.contains("state") && v["state"].is_string() ? v["state"].get<std::string>() : "broken";
            const auto* profile = wsm::runtime::macos_profile(macos);   // P6 U2: name and major version for the Manager
            items.push_back({{"name", vm->name}, {"state", state}, {"macos", macos},
                             {"macos_name", wsm::runtime::instance_macos_name(*vm)}, {"macos_version", profile ? profile->major : 0},
                             {"ready", std::filesystem::exists(vm->ready_marker())}});
        }
        return http_response(200, "OK", json{{"default", wsm::runtime::default_instance(ctx.root)}, {"instances", items}}.dump());
    }, kDefault, false, false});

    r.add({"POST", "/api/instances/default", [&ctx](const HttpRequest& req, const json& j) {
        if (ctx.jobs.serial_busy()) return busy_response();
        const auto f = j.find("name");
        if (f == j.end() || !f->is_string() || !wsm::runtime::valid_instance_name(f->get<std::string>()))
            return http_response(400, "Bad Request", json{{"ok", false}, {"error", "Invalid instance name."}}.dump());
        const std::string name = f->get<std::string>();
        std::string out;
        const auto at = ctx.runtime.list_vms(out) ? out.find('[') : std::string::npos;
        const json list = at == std::string::npos ? json() : json::parse(out.substr(at), nullptr, false);
        bool known = false;
        if (list.is_array())
            for (const auto& v : list) known = known || (v.is_object() && v.value("name", "") == name);
        if (!known) return http_response(404, "Not Found", json{{"ok", false}, {"error", "No instance named " + name + "."}}.dump());
        // The active instance changes with the default: only while no macOS runs.
        if (const auto running = wsm::runtime::running_instance(ctx.root))
            return http_response(409, "Conflict", json{{"ok", false}, {"error", wsm::runtime::one_vm_message(*running)}}.dump());
        const auto vm = *wsm::runtime::vm_paths(ctx.root, name);
        std::string err;
        if (!ctx.runtime.select(vm, err) || !ctx.provisioner.select(vm, err))
            return http_response(409, "Conflict", json{{"ok", false}, {"error", err}}.dump());
        const bool saved = wsm::runtime::set_default_instance(ctx.root, name, err);
        follow_instance_apps(ctx);   // selected either way; after the default file, for the move of the global list
        if (!saved) return http_response(500, "Internal Server Error", json{{"ok", false}, {"error", err}}.dump());
        return http_response(200, "OK", "{\"ok\":true}");
    }, kDefault, true, false});

    // P3 L2: unregister, export and import instances. Checks that can fail at once answer at once;
    // the long work runs as a serial job of kind "instance".
    struct Known { bool listed = false; size_t count = 0; };
    const auto known = [&ctx](const std::string& name) {
        Known k;
        std::string out;
        const auto at = ctx.runtime.list_vms(out) ? out.find('[') : std::string::npos;
        const json list = at == std::string::npos ? json() : json::parse(out.substr(at), nullptr, false);
        if (list.is_array())
            for (const auto& v : list) {
                if (!v.is_object()) continue;
                ++k.count;
                k.listed = k.listed || v.value("name", "") == name;
            }
        return k;
    };
    // M1: a storage move in progress (or a damaged record of one) holds every instance, disk,
    // resource and GPU change, as it holds starts.
    const auto move_wait = [&ctx]() -> std::optional<HttpResponse> {
        const auto why = wsm::runtime::move_block_reason(std::filesystem::path(ctx.root));
        if (why.empty()) return std::nullopt;
        return wsm::http::json_response(409, json{{"ok", false}, {"error", why}});
    };
    const auto fail_with = [](int status, const char* reason, const std::string& why) {
        return http_response(status, reason, json{{"ok", false}, {"error", why}}.dump());
    };
    const auto name_of = [](const json& j) -> std::optional<std::string> {
        const auto f = j.find("name");
        if (f == j.end() || !f->is_string() || !wsm::runtime::valid_instance_name(f->get<std::string>())) return std::nullopt;
        return f->get<std::string>();
    };
    const auto path_of = [](const json& j, const char* key) -> std::optional<std::filesystem::path> {
        const auto f = j.find(key);
        if (f == j.end() || !f->is_string() || f->get<std::string>().empty()) return std::nullopt;
        const std::filesystem::path p = std::filesystem::u8path(f->get<std::string>());
        if (!p.is_absolute()) return std::nullopt;
        return p;
    };
    // reims-ctl's registry: REIMS_CTL_CONFIG_DIR (wsmacd sets it for new installs), else its defaults.
    const auto registry_file = [] {
        char buf[MAX_PATH]{};
        DWORD n = GetEnvironmentVariableA("REIMS_CTL_CONFIG_DIR", buf, MAX_PATH);
        if (n > 0 && n < MAX_PATH) return std::filesystem::path(std::string(buf, n)) / "vms.toml";
        n = GetEnvironmentVariableA("XDG_CONFIG_HOME", buf, MAX_PATH);
        if (n > 0 && n < MAX_PATH && std::filesystem::path(std::string(buf, n)).is_absolute())
            return std::filesystem::path(std::string(buf, n)) / "reims-ctl" / "vms.toml";
        n = GetEnvironmentVariableA("USERPROFILE", buf, MAX_PATH);
        return std::filesystem::path(std::string(buf, n < MAX_PATH ? n : 0)) / ".config" / "reims-ctl" / "vms.toml";
    };
    // Appends the [[vm]] table, then reims-ctl must list it; otherwise the registry gets its old bytes back.
    const auto register_checked = [&ctx, known, registry_file](const std::string& name, const std::filesystem::path& dir) {
        const auto reg = registry_file();
        std::string before;
        { std::ifstream f(reg, std::ios::binary); before.assign(std::istreambuf_iterator<char>(f), {}); }
        std::string err;
        if (!wsm::runtime::register_vm(reg, name, dir, err)) return json{{"ok", false}, {"error", err}};
        if (!known(name).listed) {
            std::ofstream(reg, std::ios::binary | std::ios::trunc) << before;
            return json{{"ok", false}, {"error", "reims-ctl didn't accept the imported instance."}};
        }
        return json{{"ok", true}, {"hint", "Run \"wsmac --repair " + name + "\" to set up its macOS account for WSMac."}};
    };

    r.add({"POST", "/api/instances/unregister",
           [&ctx, known, fail_with, name_of, move_wait, job = serial_job(ctx, fixed_kind("instance"), [&ctx](const HttpRequest& req, const json& j) {
               const std::string name = j.at("name").get<std::string>();
               const auto vm = *wsm::runtime::vm_paths(ctx.root, name);
               const MaintenanceMark mark(ctx.runtime, vm);   // security review DI2
               if (auto refused = start_instance_job(ctx, vm, mark)) return wsm::http::json_response(200, *refused);
               std::string out;
               // reims-ctl deletes the VM folder (only one holding vm.toml); never our own recursive delete of it.
               // An instance registered in place keeps its folder: it is the user's (security review L4).
               if (ctx.runtime.reims_command(wsm::runtime::unregister_args(vm), &out) != 0)
                   return wsm::http::json_response(200, json{{"ok", false}, {"error", "reims-ctl couldn't delete " + name + "."}});
               std::error_code ec;
               std::filesystem::remove(wsm::runtime::in_place_mark(vm), ec);
               if (!vm.is_default()) std::filesystem::remove_all(vm.config_dir(), ec);   // WSMac's own per-instance folder
               if (wsm::runtime::default_instance(ctx.root) == name) {   // the last instance (checked before): back to setup
                   std::filesystem::remove(vm.ready_marker(), ec);
                   std::filesystem::remove(std::filesystem::path(ctx.root) / "runtime" / "config" / "default-instance", ec);
               }
               std::string err;
               if (ctx.runtime.current().name == name) {
                   const auto def = *wsm::runtime::vm_paths(ctx.root, wsm::runtime::default_instance(ctx.root));
                   ctx.runtime.select(def, err);
                   ctx.provisioner.select(def, err);
                   follow_instance_apps(ctx);
               }
               return wsm::http::json_response(200, json{{"ok", true}});
           })](const HttpRequest& req, const json& j) {
        if (ctx.jobs.serial_busy()) return busy_response();
        if (auto w = move_wait()) return *w;
        const auto name = name_of(j);
        if (!name) return fail_with(400, "Bad Request", "Invalid instance name.");
        const Known k = known(*name);
        if (!k.listed) return fail_with(404, "Not Found", "No instance named " + *name + ".");
        if (wsm::runtime::running_instance(ctx.root) == name) return fail_with(409, "Conflict", "Stop " + *name + " first.");
        if (setup_busy(ctx, *wsm::runtime::vm_paths(ctx.root, *name))) return fail_with(409, "Conflict", "macOS is still being set up.");
        const bool is_default = wsm::runtime::default_instance(ctx.root) == *name;
        if (is_default && k.count > 1) return fail_with(409, "Conflict", "Set another default first.");
        return job(req, j);
    }, kDefault, true, false});

    r.add({"POST", "/api/instances/export",
           [&ctx, known, fail_with, name_of, path_of, job = serial_job(ctx, fixed_kind("instance"), [&ctx](const HttpRequest& req, const json& j) {
               const auto vm = *wsm::runtime::vm_paths(ctx.root, j.at("name").get<std::string>());
               const MaintenanceMark mark(ctx.runtime, vm);   // security review DI2: the disk is read for hours
               if (auto refused = start_instance_job(ctx, vm, mark)) return wsm::http::json_response(200, *refused);
               const auto file = std::filesystem::u8path(j.at("file").get<std::string>());
               const std::string qemu_img = ctx.root + "\\runtime\\reims-ctl\\qemu\\current\\bin\\qemu-img.exe";
               const wsm::runtime::Compact compact = [&qemu_img, &ctx](const std::filesystem::path& src, const std::filesystem::path& dst, std::string& err) {
                   const auto run = wsm::runtime::run_reims(qemu_img, ctx.root, "convert -c -O qcow2 \"" + src.string() + "\" \"" + dst.string() + "\"",
                                                            std::chrono::hours(6));
                   if (run.started && !run.timed_out && run.exit_code == 0) return true;
                   err = "qemu-img couldn't compact the disk: " + run.output;
                   return false;
               };
               const std::string macos = wsm::runtime::instance_macos(vm);   // "unknown" travels as such (L-320)
               std::string err;
               if (!wsm::runtime::export_instance(vm, macos, file, compact, err)) return wsm::http::json_response(200, json{{"ok", false}, {"error", err}});
               return wsm::http::json_response(200, json{{"ok", true}, {"file", file.string()}});
           })](const HttpRequest& req, const json& j) {
        if (ctx.jobs.serial_busy()) return busy_response();
        const auto name = name_of(j);
        const auto file = path_of(j, "file");
        if (!name || !file) return fail_with(400, "Bad Request", "Give an instance name and the full path of a .tar file.");
        if (file->extension() != ".tar") return fail_with(400, "Bad Request", "The export file must end in .tar.");
        std::error_code ec;
        if (!std::filesystem::is_directory(file->parent_path(), ec)) return fail_with(400, "Bad Request", "The export folder doesn't exist.");
        if (std::filesystem::exists(*file, ec)) return fail_with(409, "Conflict", "The file already exists.");
        if (!known(*name).listed) return fail_with(404, "Not Found", "No instance named " + *name + ".");
        if (wsm::runtime::running_instance(ctx.root) == name) return fail_with(409, "Conflict", "Stop " + *name + " first.");
        if (setup_busy(ctx, *wsm::runtime::vm_paths(ctx.root, *name))) return fail_with(409, "Conflict", "macOS is still being set up.");
        return job(req, j);
    }, kDefault, true, false});

    // Import of a tar (into the instance's folder or "dir"), or in place: "dir" already holds the VM.
    const auto import_route = [&ctx, known, fail_with, name_of, path_of, register_checked, move_wait](bool in_place) {
        return [&ctx, known, fail_with, name_of, path_of, in_place, move_wait,
                job = serial_job(ctx, fixed_kind("instance"), [&ctx, in_place, path_of, register_checked](const HttpRequest& req, const json& j) {
                    const std::string name = j.at("name").get<std::string>();
                    const auto dir = path_of(j, "dir").value_or(wsm::runtime::vm_paths(ctx.root, name)->vm_dir());
                    std::string err;
                    const std::string qemu_img = ctx.root + "\\runtime\\reims-ctl\\qemu\\current\\bin\\qemu-img.exe";
                    const wsm::runtime::ImageInfo info = [&qemu_img, &ctx](const std::filesystem::path& image, std::string& out, std::string& e) {
                        const auto run = wsm::runtime::run_reims(qemu_img, ctx.root, "info --output=json \"" + image.string() + "\"",
                                                                 std::chrono::minutes(2));
                        if (run.started && !run.timed_out && run.exit_code == 0) { out = run.output; return true; }
                        e = "qemu-img couldn't check " + image.filename().string() + ": " + run.output;
                        return false;
                    };
                    const auto vm = *wsm::runtime::vm_paths(ctx.root, name);
                    // L-320: a new MAC and a free SSH port, as a new instance gets, never the source's.
                    if (!in_place && !wsm::runtime::import_instance(std::filesystem::u8path(j.at("file").get<std::string>()), name, dir, info,
                                                                    wsm::runtime::instance_ssh_port(ctx.root, vm), err))
                        return wsm::http::json_response(200, json{{"ok", false}, {"error", err}});
                    // L4: marked before it is registered, so its unregister can never delete the user's folder.
                    if (in_place && !wsm::runtime::mark_in_place(vm, err))
                        return wsm::http::json_response(200, json{{"ok", false}, {"error", err}});
                    // L-320: the export's macOS, as setup records it; none when the export doesn't name a known one.
                    std::error_code mec;
                    std::filesystem::remove(vm.config_dir() / "macos", mec);
                    if (const auto macos = wsm::runtime::exported_macos(dir); !macos.empty()) {
                        std::filesystem::create_directories(vm.config_dir(), mec);
                        std::ofstream(vm.config_dir() / "macos") << macos << "\n";
                    }
                    json result = register_checked(name, dir);
                    std::error_code ec;
                    if (in_place && !result.value("ok", false)) std::filesystem::remove(wsm::runtime::in_place_mark(vm), ec);
                    return wsm::http::json_response(200, result);
                })](const HttpRequest& req, const json& j) {
            if (ctx.jobs.serial_busy()) return busy_response();
            if (auto w = move_wait()) return *w;
            const auto name = name_of(j);
            if (!name) return fail_with(400, "Bad Request", "Invalid instance name.");
            if (known(*name).listed) return fail_with(409, "Conflict", "An instance named " + *name + " already exists.");
            if (in_place) {
                const auto dir = path_of(j, "dir");
                if (!dir) return fail_with(400, "Bad Request", "Give the full path of the instance's folder.");
                std::string toml;
                { std::ifstream f(*dir / "vm.toml", std::ios::binary); toml.assign(std::istreambuf_iterator<char>(f), {}); }
                if (toml.find("name = \"" + *name + "\"") == std::string::npos)
                    return fail_with(400, "Bad Request", "The folder's vm.toml must name the instance " + *name + ".");
            } else if (!path_of(j, "file")) {
                return fail_with(400, "Bad Request", "Give the full path of the .tar file.");
            }
            return job(req, j);
        };
    };
    r.add({"POST", "/api/instances/import", import_route(false), kDefault, true, false});
    r.add({"POST", "/api/instances/import-in-place", import_route(true), kDefault, true, false});

    // P4 V1 (decision D-4): offline snapshots of a stopped instance with the bundled qemu-img.
    // ctx.qemu_img, when set, stands in for it (tests).
    const auto qemu_img_tool = [&ctx]() -> RunTool {
        if (ctx.qemu_img) return ctx.qemu_img;
        return [&ctx](const std::string& args, std::string& out) {
            const auto run = wsm::runtime::run_reims(ctx.root + "\\runtime\\reims-ctl\\qemu\\current\\bin\\qemu-img.exe", ctx.root,
                                                     args, std::chrono::hours(2));
            out = run.output;
            return run.started && !run.timed_out ? run.exit_code : -1;
        };
    };
    r.add({"GET", "/api/instances/snapshots", [&ctx, known, fail_with, qemu_img_tool](const HttpRequest& req, const json& j) {
        const auto name = wsm::http::query_param(req.query, "name");
        if (!name || !wsm::runtime::valid_instance_name(*name)) return fail_with(400, "Bad Request", "Give an instance name.");
        if (!known(*name).listed) return fail_with(404, "Not Found", "No instance named " + *name + ".");
        if (wsm::runtime::running_instance(ctx.root) == name) return fail_with(409, "Conflict", "Stop " + *name + " first.");
        std::vector<std::string> list;
        std::string err;
        if (!snapshot_list(*wsm::runtime::vm_paths(ctx.root, *name), qemu_img_tool(), list, err))
            return wsm::http::json_response(500, json{{"ok", false}, {"error", err}});
        return wsm::http::json_response(200, json{{"ok", true}, {"snapshots", list}});
    }, 30s, true, false});
    r.add({"POST", "/api/instances/snapshot",
           [&ctx, known, fail_with, name_of, move_wait, job = serial_job(ctx, fixed_kind("instance"), [&ctx, qemu_img_tool](const HttpRequest& req, const json& j) {
               const auto vm = *wsm::runtime::vm_paths(ctx.root, j.at("name").get<std::string>());
               const std::string snap = j.at("snapshot").get<std::string>(), action = j.at("action").get<std::string>();
               const MaintenanceMark mark(ctx.runtime, vm);
               if (auto refused = start_instance_job(ctx, vm, mark)) return wsm::http::json_response(200, *refused);
               std::string err;
               const bool ok = action == "create"  ? snapshot_create(vm, snap, qemu_img_tool(), err)
                             : action == "restore" ? snapshot_restore(vm, snap, qemu_img_tool(), err)
                                                   : snapshot_delete(vm, snap, qemu_img_tool(), err);
               return wsm::http::json_response(200, ok ? json{{"ok", true}} : json{{"ok", false}, {"error", err}});
           })](const HttpRequest& req, const json& j) {
        if (auto wait = move_wait()) return *wait;
        const auto name = name_of(j);
        const auto snap = j.find("snapshot"), action = j.find("action");
        if (!name || snap == j.end() || !snap->is_string() || !wsm::runtime::valid_instance_name(snap->get<std::string>()))
            return fail_with(400, "Bad Request", "Give an instance name and a snapshot name (a-z, 0-9 and -).");
        if (action == j.end() || !action->is_string() ||
            (*action != "create" && *action != "restore" && *action != "delete"))
            return fail_with(400, "Bad Request", "The action is create, restore or delete.");
        if (!known(*name).listed) return fail_with(404, "Not Found", "No instance named " + *name + ".");
        if (wsm::runtime::running_instance(ctx.root) == name) return fail_with(409, "Conflict", "Stop " + *name + " first.");
        if (setup_busy(ctx, *wsm::runtime::vm_paths(ctx.root, *name))) return fail_with(409, "Conflict", "macOS is still being set up.");
        return job(req, j);
    }, kDefault, true, false});

    // P4 V2 (decision D-5): a full copy of a stopped instance, registered under a new name. It keeps
    // the source's guest key, password and pinned host key (no repair); the MAC and SSH port are new.
    r.add({"POST", "/api/instances/clone",
           [&ctx, known, fail_with, name_of, move_wait, job = serial_job(ctx, fixed_kind("instance"), [&ctx, qemu_img_tool, register_checked](const HttpRequest& req, const json& j) {
               const auto src = *wsm::runtime::vm_paths(ctx.root, j.at("name").get<std::string>());
               const auto dst = *wsm::runtime::vm_paths(ctx.root, j.at("new_name").get<std::string>());
               const MaintenanceMark mark(ctx.runtime, src);   // the source disk is read for hours
               if (auto refused = start_instance_job(ctx, src, mark)) return wsm::http::json_response(200, *refused);
               const auto tool = qemu_img_tool();
               const wsm::runtime::Compact copy_disk = [&tool](const std::filesystem::path& from, const std::filesystem::path& to, std::string& err) {
                   std::string out;
                   if (tool("convert -O qcow2 \"" + from.string() + "\" \"" + to.string() + "\"", out) == 0) return true;
                   err = "qemu-img couldn't copy the disk: " + out;
                   return false;
               };
               std::string err;
               if (!wsm::runtime::clone_instance(src, dst, copy_disk, wsm::runtime::instance_ssh_port(ctx.root, dst), err))
                   return wsm::http::json_response(200, json{{"ok", false}, {"error", err}});
               json result = register_checked(dst.name, dst.vm_dir());
               if (!result.value("ok", false)) {
                   std::error_code ec;
                   std::filesystem::remove_all(dst.vm_dir(), ec);
                   if (!dst.is_default()) std::filesystem::remove_all(dst.config_dir(), ec);
                   return wsm::http::json_response(200, result);
               }
               return wsm::http::json_response(200, json{{"ok", true}});   // no repair hint: the clone keeps its account
           })](const HttpRequest& req, const json& j) {
        if (auto wait = move_wait()) return *wait;
        const auto name = name_of(j);
        const auto to = j.find("new_name");
        if (!name || to == j.end() || !to->is_string() || !wsm::runtime::valid_instance_name(to->get<std::string>()))
            return fail_with(400, "Bad Request", "Give the instance to copy and a new name (a-z, 0-9 and -).");
        if (!known(*name).listed) return fail_with(404, "Not Found", "No instance named " + *name + ".");
        if (wsm::runtime::running_instance(ctx.root) == name) return fail_with(409, "Conflict", "Stop " + *name + " first.");
        if (setup_busy(ctx, *wsm::runtime::vm_paths(ctx.root, *name))) return fail_with(409, "Conflict", "macOS is still being set up.");
        const std::string new_name = to->get<std::string>();
        std::error_code ec;
        if (known(new_name).listed || std::filesystem::exists(wsm::runtime::vm_paths(ctx.root, new_name)->vm_dir(), ec))
            return fail_with(409, "Conflict", "An instance named " + new_name + " exists.");
        return job(req, j);
    }, kDefault, true, false});

    r.add({"POST", "/api/vm/compact", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // Settings > Free up space: done the next time no Mac app is open for a few minutes.
        std::ofstream(ctx.root + "\\runtime\\config\\compact-pending") << "asked\n";
        resp = http_response(200, "OK", "{\"ok\":true,\"scheduled\":true}");
        return resp;
    }, kDefault, true, false});

    // Dynamic resources: storage move, disk size, job cancel (docs/superpowers/specs/
    // 2026-12-08-dynamic-resources-design.md, section 8). Checks answer 400/409 before a job starts.
    const auto refuse = [](int status, const std::string& why) { return wsm::http::json_response(status, json{{"ok", false}, {"error", why}}); };
    const auto utf8 = [](const std::filesystem::path& p) {
        const auto s = p.u8string();
        return std::string(reinterpret_cast<const char*>(s.data()), s.size());
    };
    const auto from_utf8 = [](const std::string& s) { return std::filesystem::path(std::u8string(s.begin(), s.end())); };
    const auto share_roots = [&ctx] {
        const std::filesystem::path root(ctx.root);
        std::vector<std::filesystem::path> out;
        for (const auto& e : load_shares(root)) out.push_back(e.path);
        out.push_back(default_share_folder(root));
        return out;
    };
    // The live WebDAV learns a move's folders at once; share_protected_paths adds them at startup.
    const auto protect = [&ctx](const std::vector<std::filesystem::path>& extra) {
        auto p = ctx.share.protected_paths();
        p.insert(p.end(), extra.begin(), extra.end());
        ctx.share.set_protected_paths(std::move(p));
    };
    const auto serial_controlled = [&ctx](const char* kind, std::function<json(wsm::runtime::JobControl&)> work) {
        if (ctx.provisioner.busy()) return busy_response();
        const auto id = ctx.jobs.start_controlled(kind, std::move(work), true);
        if (id == 0) return busy_response();
        return wsm::http::json_response(202, {{"ok", true}, {"job", id}});
    };
    const auto running_here = [&ctx] { return wsm::runtime::running_instance(ctx.root); };

    r.add({"GET", "/api/settings/storage", [&ctx, utf8, from_utf8, running_here](const HttpRequest& req, const json& j) {
        const std::filesystem::path root(ctx.root);
        const auto path = wsm::runtime::runtime_storage_path(root);
        ULARGE_INTEGER free{};
        GetDiskFreeSpaceExW(path.c_str(), &free, nullptr, nullptr);
        json move = nullptr;
        if (const auto jn = wsm::runtime::read_move_journal(root))
            move = {{"state", jn->at("state")}, {"from", jn->value("from", "")}, {"to", jn->at("to")},
                    {"proven", jn->value("proven", false)}, {"old_copy_bytes", jn->value("old_copy_bytes", 0ull)}};
        // Instances registered outside the storage (imported in place) are not moved.
        json not_moved = json::array();
        std::string out;
        if (ctx.runtime.list_vms(out)) {
            const auto list = json::parse(out, nullptr, false);
            const auto vms = (root / "runtime" / "reims-ctl" / "vms").lexically_normal();
            if (list.is_array())
                for (const auto& v : list)
                    if (v.is_object() && v.contains("dir") && v["dir"].is_string() &&
                        _wcsicmp(from_utf8(v["dir"].get<std::string>()).lexically_normal().parent_path().c_str(), vms.c_str()) != 0)
                        not_moved.push_back(v.value("name", ""));
        }
        const auto running = running_here();
        return wsm::http::json_response(200, json{{"ok", true}, {"path", utf8(path)}, {"used_bytes", wsm::runtime::storage_used_bytes(root)},
                                                  {"free_bytes", free.QuadPart}, {"running", running ? json(*running) : json(nullptr)},
                                                  {"move", move}, {"not_moved", not_moved}});
    }, 30s, true, false});

    r.add({"POST", "/api/settings/storage/move", [&ctx, refuse, from_utf8, share_roots, protect, serial_controlled, running_here](
                                                     const HttpRequest& req, const json& j) {
        // D1: a location per instance and external drives come later, as these optional fields.
        if (j.contains("instance") || j.contains("allow_removable")) return refuse(400, "Not supported yet.");
        const std::filesystem::path root(ctx.root);
        std::optional<std::filesystem::path> dest;
        if (j.contains("destination")) {
            if (!j["destination"].is_string() || j["destination"].get<std::string>().empty()) return refuse(400, "destination must be a folder path.");
            dest = from_utf8(j["destination"].get<std::string>());
        }
        if (const auto running = running_here()) return refuse(409, wsm::runtime::one_vm_message(*running));
        if (wsm::runtime::read_move_journal(root)) return refuse(409, "A storage move is already in progress. Resume it or roll it back.");
        if (dest)
            if (const auto why = wsm::runtime::check_move_destination(root, *dest, share_roots(), wsm::runtime::real_move_env()); !why.empty())
                return refuse(400, why);
        return serial_controlled("storage-move", [&ctx, dest, from_utf8, share_roots, protect](wsm::runtime::JobControl& c) -> json {
            const std::filesystem::path root(ctx.root);
            auto picked = dest;
            if (!picked) {
                const auto s = ctx.pick_folder ? ctx.pick_folder() : pick_storage_folder();
                if (s.empty()) return {{"ok", false}, {"cancelled", true}};
                picked = from_utf8(s);
            }
            protect({picked->lexically_normal() / "WSMac-Runtime", wsm::runtime::runtime_storage_path(root)});
            return wsm::runtime::move_storage(root, *picked, share_roots(), wsm::runtime::real_move_env(), &c);
        });
    }, kDefault, true, false});

    r.add({"POST", "/api/settings/storage/move/resume", [&ctx, refuse, protect, serial_controlled, running_here](const HttpRequest& req, const json& j) {
        const std::filesystem::path root(ctx.root);
        const auto jn = wsm::runtime::read_move_journal(root);
        if (!jn || jn->at("state") == "switched") return refuse(409, "There is no unfinished storage move.");
        if (const auto running = running_here()) return refuse(409, wsm::runtime::one_vm_message(*running));
        protect(wsm::runtime::move_protected_paths(root));
        return serial_controlled("storage-move", [&ctx](wsm::runtime::JobControl& c) {
            return wsm::runtime::resume_move(std::filesystem::path(ctx.root), wsm::runtime::real_move_env(), &c);
        });
    }, kDefault, true, false});

    r.add({"POST", "/api/settings/storage/move/rollback", [&ctx, refuse, serial_controlled](const HttpRequest& req, const json& j) {
        const auto jn = wsm::runtime::read_move_journal(std::filesystem::path(ctx.root));
        if (!jn || (jn->at("state") != "copying" && jn->at("state") != "copied"))
            return refuse(409, "Only a move that has not switched to the new location can be rolled back.");
        return serial_controlled("storage-move", [&ctx](wsm::runtime::JobControl&) {
            return wsm::runtime::rollback_move(std::filesystem::path(ctx.root));
        });
    }, kDefault, true, false});

    r.add({"POST", "/api/settings/storage/cleanup", [&ctx, refuse, serial_controlled](const HttpRequest& req, const json& j) {
        const auto jn = wsm::runtime::read_move_journal(std::filesystem::path(ctx.root));
        if (!jn || jn->at("state") != "switched") return refuse(409, "There is no old copy to delete.");
        if (!jn->value("proven", false)) return refuse(409, "Start macOS once from the new location first.");
        return serial_controlled("storage-cleanup", [&ctx](wsm::runtime::JobControl&) {
            return wsm::runtime::cleanup_move(std::filesystem::path(ctx.root));
        });
    }, kDefault, true, false});

    const auto selected_disk = [&ctx] { return ctx.runtime.current().vm_dir() / "disk.qcow2"; };
    const auto drive_free = [&ctx](const std::filesystem::path& dir) {
        ULARGE_INTEGER free{};
        std::error_code ec;
        const auto where = std::filesystem::exists(dir, ec) ? dir : wsm::runtime::runtime_storage_path(std::filesystem::path(ctx.root));
        return GetDiskFreeSpaceExW(where.c_str(), &free, nullptr, nullptr) ? free.QuadPart : 0ull;
    };

    r.add({"GET", "/api/settings/disk", [&ctx, guest_command, selected_disk, drive_free, running_here](const HttpRequest& req, const json& j) {
        const auto vm = ctx.runtime.current();
        const auto disk = selected_disk();
        std::error_code ec;
        const uint64_t virt = wsm::runtime::qcow2_virtual_size(disk).value_or(0);
        uint64_t file = std::filesystem::file_size(disk, ec);
        if (ec) file = 0;
        const bool running = running_here() == vm.name;
        // D4: the guest's own numbers while it is connected; the file's size is a lower bound.
        std::optional<uint64_t> guest_used;
        std::string out;
        if (running && guest_command("df -k /System/Volumes/Data", &out) == 0) guest_used = wsm::runtime::parse_df_used(out);
        const uint64_t used = guest_used.value_or(file);
        return wsm::http::json_response(200, json{
            {"ok", true}, {"instance", vm.name}, {"virtual_bytes", virt}, {"file_bytes", file}, {"used_bytes", used},
            {"used_source", guest_used ? "guest" : "host"}, {"nearly_full", wsm::runtime::disk_nearly_full(used, virt)},
            {"host_free_bytes", drive_free(vm.vm_dir())},
            {"max_bytes", load_wsmac_config(wsmac_config_path()).max_disk_bytes}, {"running", running},
            {"grow_pending", std::filesystem::exists(vm.vm_dir() / "disk-grow-pending", ec)},
            {"grow_failed", std::filesystem::exists(vm.vm_dir() / "disk-grow-failed", ec)}});
    }, 30s, false, false});

    r.add({"POST", "/api/settings/disk", [&ctx, refuse, selected_disk, drive_free, running_here, move_wait](const HttpRequest& req, const json& j) {
        if (auto w = move_wait()) return *w;
        if (!j.contains("size_gib") || !j["size_gib"].is_number_integer() || j["size_gib"].get<long long>() <= 0 ||
            j["size_gib"].get<long long>() > (1ll << 26))
            return refuse(400, "size_gib must be a whole number of GB.");
        if (j.contains("restart") && !j["restart"].is_boolean()) return refuse(400, "restart must be true or false.");
        const bool restart = j.value("restart", false);
        const auto vm = ctx.runtime.current();
        std::error_code ec;
        if (std::filesystem::exists(vm.setup_running(), ec)) return refuse(409, "macOS is still being set up.");
        const auto virt = wsm::runtime::qcow2_virtual_size(selected_disk());
        if (!virt) return refuse(409, "The macOS disk wasn't found.");
        const uint64_t bytes = static_cast<uint64_t>(j["size_gib"].get<long long>()) << 30;
        if (const auto why = wsm::runtime::disk_grow_error(*virt, bytes, load_wsmac_config(wsmac_config_path()).max_disk_bytes); !why.empty())
            return refuse(400, why);
        if (running_here() == vm.name && !restart) return refuse(409, "Stop macOS first, or let WSMac restart it.");
        if (ctx.provisioner.busy()) return busy_response();
        uint64_t file = std::filesystem::file_size(selected_disk(), ec);
        if (ec) file = 0;
        // D4: allowed, but the drive could fill up before macOS does, which pauses macOS.
        const bool overcommit = bytes - file > drive_free(vm.vm_dir());
        const std::string name = vm.name;
        const auto id = ctx.jobs.start("disk-resize", [&ctx, bytes, restart, overcommit, name] {
            wsm::runtime::RestartSteps s;
            s.running = [&ctx, name] { return wsm::runtime::running_instance(ctx.root) == name; };
            s.stop = [&ctx](std::string& e) { return ctx.runtime.shutdown(e); };
            s.apply = [&ctx, bytes](std::string& e) { return ctx.runtime.grow_disk(bytes, e); };
            s.undo = [](std::string&) { return true; };   // a failed grow changed nothing
            s.start = [&ctx](std::string& e) { return ctx.runtime.ensure_running(e); };
            json out = wsm::runtime::apply_change(s, restart);
            if (out.at("ok") == true) {
                out.erase("restart_needed");
                out["virtual_bytes"] = bytes;
                out["warn_overcommit"] = overcommit;
            }
            return out;
        }, true);
        if (id == 0) return busy_response();
        return wsm::http::json_response(202, json{{"ok", true}, {"job", id}});
    }, kDefault, true, false});

}

} // namespace wsm::runtime
