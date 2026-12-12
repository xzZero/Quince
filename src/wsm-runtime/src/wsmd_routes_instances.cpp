// quinced's instances route group (P4): instances, snapshots and clone.
// Moved verbatim from wsmd_routes.cpp by P1 A5a; not built until P4.
// P4 brings back in WsmdContext: qemu_img (beta.1: the instance import tests). It uses core
// helpers of wsmd_routes.cpp (serial_job, fixed_kind, busy_response, http_response,
// follow_instance_apps), which P4 shares.
//
// P3 D1 moved the storage, disk and compact routes to wsmd_routes_storage.cpp (built) and
// restored the storage-move guard (move_block_reason) in wsmd_routes.cpp (/api/setup/begin,
// /api/vm/start, and move_wait in /api/settings/resources and /api/settings/gpu) and in
// RuntimeHost. move_wait below is this group's own copy for the instance routes.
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
    if (!mark.ok()) return json{{"ok", false}, {"error", "Quince couldn't mark " + vm.name + " as busy."}};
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
                                          json{{"ok", false}, {"error", "Quince couldn't list the macOS instances."}}.dump());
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
        return json{{"ok", true}, {"hint", "Run \"wsmac --repair " + name + "\" to set up its macOS account for Quince."}};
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
}

} // namespace wsm::runtime
