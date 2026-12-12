// quinced's instances route group (P4): instances, export, import, snapshots and clone (WSMac
// beta.1's routes; P1 A5a moved them here, P4 R1 ported them). qemu-img is the bundled one
// (wsm::core::tool_path) through run_reims: an argv, no shell; ctx.qemu_img stands in for it in tests.
// Every mutating route, and export, first waits for a storage move (move_wait, J13).
#include "wsm/wsmd_routes.hpp"
#include "wsm/instance_archive.hpp"
#include "wsm/instance_snapshot.hpp"
#include "wsm/storage_move.hpp"
#include "wsmd_routes_internal.hpp"

#include "wsm/macos_profile.hpp"
#include "wsm/paths.hpp"
#include "wsm/reims_args.hpp"
#include "wsm/reims_registry.hpp"
#include "wsm/reims_runner.hpp"
#include "wsm/ssh_port.hpp"
#include "wsm/wsmac_config.hpp"

#include <sys/statvfs.h>

#include <filesystem>
#include <fstream>

// Every handler has the router's (request, body) signature; many use neither.
#pragma GCC diagnostic ignored "-Wunused-parameter"

namespace wsm::runtime {
namespace {

using wsm::http::HttpRequest;
using wsm::http::HttpResponse;
using json = nlohmann::json;
using namespace std::chrono_literals;
using namespace routes_internal;   // kDefault, busy_response, serial_job, fixed_kind, follow_instance_apps

HttpResponse http_response(int code, const std::string& /*reason*/, const std::string& body) {
    return HttpResponse{code, body, "application/json", {}};
}

// Security review DL1: setup stops and starts QEMU itself, past the maintenance marker, so no
// instance job runs while it does (its marker can name another instance than vm: setup's own).
bool setup_busy(WsmdContext& ctx, const VmPaths& vm) {
    std::error_code ec;
    return ctx.provisioner.busy() || std::filesystem::exists(vm.setup_running(), ec);
}

// Security review L3: while a snapshot, restore, clone or export job works on an instance's disk
// (or unregister deletes it), its maintenance marker makes RuntimeHost::ensure_running refuse to
// start it. RuntimeHost writes it under its start lock (DL2). quinced removes markers left by a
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
std::optional<json> start_instance_job(WsmdContext& ctx, const VmPaths& vm, const MaintenanceMark& mark, bool check_folder = true) {
    if (!mark.ok()) return json{{"ok", false}, {"error", "Quince couldn't mark " + vm.name + " as busy."}};
    if (setup_busy(ctx, vm)) return json{{"ok", false}, {"error", "macOS is still being set up."}};
    if (wsm::runtime::running_instance(ctx.root) == vm.name) return json{{"ok", false}, {"error", "Stop " + vm.name + " first."}};
    // L-810: never work on one folder while reims-ctl records another (unregister goes on, keeping files).
    if (const auto why = wsm::runtime::instance_dir_conflict(vm); check_folder && !why.empty()) return json{{"ok", false}, {"error", why}};
    return std::nullopt;
}

// qemu-img (wsm::core::tool_path: the AppImage's bundled one, else the root's) through run_reims:
// split_reims_args builds its argv (no shell), and LC_ALL=C. Callers quote each path with '"', so no
// path may hold one: path_of refuses such user paths, and this a root holding one. ctx.qemu_img in tests.
RunTool qemu_img_tool(WsmdContext& ctx, std::chrono::milliseconds limit) {
    if (ctx.qemu_img) return ctx.qemu_img;
    return [&ctx, limit](const std::string& args, std::string& out) {
        if (ctx.root.find('"') != std::string::npos) { out = "The data folder's path holds a '\"'."; return -1; }
        const auto run = run_reims(wsm::core::tool_path("qemu-img", ctx.root).string(), ctx.root, args, limit);
        out = run.output;
        return run.started && !run.timed_out ? run.exit_code : -1;
    };
}

// P4 R1: export and clone write copies of vm's disk into dir: copies x its allocated size + 1 GiB must
// fit there, or 409 with A1's text. Before the job starts. Export needs 2 (the compacted disk is staged
// beside the tar while the tar is written), clone 1. L-406: the copy is flattened, so the allocated size
// is the sum of actual-size over the whole backing chain (qemu-img info --backing-chain): an upper bound,
// since the flattened copy holds at most every layer's allocated data.
std::optional<HttpResponse> space_refusal(WsmdContext& ctx, const VmPaths& vm, const std::filesystem::path& dir, uint64_t copies) {
    std::string out;
    const int rc = qemu_img_tool(ctx, std::chrono::minutes(2))("info --backing-chain --output=json \"" + (vm.vm_dir() / "disk.qcow2").string() + "\"", out);
    // The JSON starts on the first line that begins with [ or {: run_reims merges stderr, and a warning before it may hold either.
    size_t at = 0;
    while (at < out.size() && out[at] != '[' && out[at] != '{') {
        const auto nl = out.find('\n', at);
        at = nl == std::string::npos ? out.size() : nl + 1;
    }
    json chain = rc == 0 && at < out.size() ? json::parse(out.substr(at), nullptr, false) : json();
    if (chain.is_object()) chain = json::array({chain});
    uint64_t actual = 0;
    bool ok = chain.is_array() && !chain.empty();
    for (const auto& image : ok ? chain : json::array()) {
        ok = ok && image.is_object() && image.contains("actual-size") && image["actual-size"].is_number_unsigned();
        if (ok) actual += image["actual-size"].get<uint64_t>();
    }
    if (!ok) return wsm::http::json_response(500, json{{"ok", false}, {"error", "qemu-img couldn't check disk.qcow2: " + out}});
    const uint64_t need = copies * actual + (1ull << 30);
    // vms/ doesn't exist yet when every instance lives outside it (T2 Step 2): the copy lands on the
    // file system of the nearest folder that exists.
    std::filesystem::path at_dir = dir;
    std::error_code ec;
    while (!std::filesystem::exists(at_dir, ec) && at_dir.has_relative_path()) at_dir = at_dir.parent_path();
    struct statvfs v{};
    const uint64_t have = ::statvfs(at_dir.c_str(), &v) == 0 ? static_cast<uint64_t>(v.f_bavail) * v.f_frsize : 0;
    if (need <= have) return std::nullopt;
    constexpr uint64_t gb = 1000000000ull;
    return wsm::http::json_response(409, json{{"ok", false}, {"error", "Not enough free space in " + dir.string() + ": " +
        std::to_string((need + gb - 1) / gb) + " GB needed, " + std::to_string(have / gb) + " GB free."}});
}

// M2: an import's folder is outside the root's VM folders, or exactly the instance's own one
// (symlinks resolved), so an import never writes into, or registers, another instance's folder.
bool folder_allowed(WsmdContext& ctx, const std::string& name, const std::filesystem::path& dir) {
    std::error_code ec;
    const auto own = wsm::runtime::vm_paths(ctx.root, name)->vm_dir();
    const auto vms = std::filesystem::weakly_canonical(own.parent_path(), ec);
    const auto d = std::filesystem::weakly_canonical(dir, ec);
    if (ec) return false;
    if (d == std::filesystem::weakly_canonical(own, ec)) return true;
    const auto rel = d.lexically_relative(vms);
    return rel.empty() || *rel.begin() == "..";
}

// M4: vm.toml's top-level key `name` is exactly name (not a substring such as hostname = "...").
bool toml_names(const std::filesystem::path& file, const std::string& name) {
    std::ifstream f(file, std::ios::binary);
    for (std::string line; std::getline(f, line);) {
        std::string s;
        for (const char c : line) if (c != ' ' && c != '\t' && c != '\r') s += c;
        if (!s.empty() && s[0] == '[') return false;   // past the top-level keys
        if (s == "name=\"" + name + "\"" || s == "name='" + name + "'") return true;
    }
    return false;
}

} // namespace

void register_instance_routes(wsm::http::ApiRouter& r, WsmdContext& ctx) {
    // M1: a storage move in progress (or a damaged record of one) holds every instance, disk,
    // resource and GPU change, as it holds starts.
    const auto move_wait = [&ctx]() -> std::optional<HttpResponse> {
        const auto why = wsm::runtime::move_block_reason(std::filesystem::path(ctx.root));
        if (why.empty()) return std::nullopt;
        return wsm::http::json_response(409, json{{"ok", false}, {"error", why}});
    };
    // P3 L1: instances are the VMs in Quince's reims-ctl registry; the default one is named in
    // runtime/config/default-instance.
    r.add({"GET", "/api/instances", [&ctx](const HttpRequest& req, const json& j) {
        const auto failed = http_response(500, "Internal Server Error",
                                          json{{"ok", false}, {"error", "Quince couldn't list the macOS instances."}}.dump());
        std::string out;
        if (!ctx.runtime.list_vms(out)) return failed;
        const auto at = out.find('[');   // reims-ctl may print notes before its JSON
        const json list = at == std::string::npos ? json() : json::parse(out.substr(at), nullptr, false);
        if (!list.is_array()) return failed;
        json items = json::array();
        const std::string configured = wsm::runtime::load_wsmac_config(wsm::runtime::wsmac_config_path()).runtime_graphics;
        for (const auto& v : list) {
            if (!v.is_object() || !v.contains("name") || !v["name"].is_string()) continue;
            const auto vm = wsm::runtime::vm_paths(ctx.root, v["name"].get<std::string>());
            if (!vm) continue;   // not a name Quince gives
            const std::string macos = wsm::runtime::instance_macos(*vm);   // recorded by setup or import (H1, L-320)
            const std::string state = v.contains("state") && v["state"].is_string() ? v["state"].get<std::string>() : "broken";
            const auto* profile = wsm::runtime::macos_profile(macos);   // P6 U2: name and major version for the Manager
            items.push_back({{"name", vm->name}, {"state", state}, {"macos", macos},
                             {"macos_name", wsm::runtime::instance_macos_name(*vm)}, {"macos_version", profile ? profile->major : 0},
                             {"ready", std::filesystem::exists(vm->ready_marker())},
                             {"graphics", wsm::runtime::graphics_for(profile, configured)}});   // P4 V2: what P1's start sets
        }
        return http_response(200, "OK", json{{"default", wsm::runtime::default_instance(ctx.root)}, {"instances", items}}.dump());
    }, kDefault, false, false});

    r.add({"POST", "/api/instances/default", [&ctx, move_wait](const HttpRequest& req, const json& j) {
        if (auto w = move_wait()) return *w;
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
        const std::filesystem::path p(f->get<std::string>());
        // run_reims splits qemu-img and tar arguments at '"' (split_reims_args): no path may hold one,
        // nor NUL or another control character (M1), nor ' (register_vm refuses it; final review M1).
        for (const unsigned char c : f->get<std::string>())
            if (c == '"' || c == '\'' || c < 0x20 || c == 0x7f) return std::nullopt;
        if (!p.is_absolute()) return std::nullopt;
        return p;
    };
    // Appends the [[vm]] table, then reims-ctl must list it; otherwise the registry gets its old bytes back.
    const auto register_checked = [&ctx, known](const std::string& name, const std::filesystem::path& dir) {
        const auto reg = wsm::runtime::reims_registry_file();   // REIMS_CTL_CONFIG_DIR: quinced sets it for new installs
        std::string before, err;
        if (!wsm::runtime::read_registry(reg, before, err) || !wsm::runtime::register_vm(reg, name, dir, err)) return json{{"ok", false}, {"error", err}};
        if (!known(name).listed) {
            const bool restored = wsm::runtime::write_registry(reg, before, err);   // atomic, as register_vm wrote it
            return json{{"ok", false}, {"error", std::string("reims-ctl didn't accept the imported instance.") +
                                                 (restored ? "" : " " + err + " Its entry for " + name + " is still there.")}};
        }
        return json{{"ok", true}, {"hint", "Run \"quince --repair " + name + "\" to set up its macOS account for Quince."}};
    };

    r.add({"POST", "/api/instances/unregister",
           [&ctx, known, fail_with, name_of, move_wait, job = serial_job(ctx, fixed_kind("instance"), [&ctx](const HttpRequest& req, const json& j) {
               const std::string name = j.at("name").get<std::string>();
               const auto vm = *wsm::runtime::vm_paths(ctx.root, name);
               const MaintenanceMark mark(ctx.runtime, vm);   // security review DI2
               if (auto refused = start_instance_job(ctx, vm, mark, false)) return wsm::http::json_response(200, *refused);
               std::string out;
               // reims-ctl deletes the VM folder (only one holding vm.toml); never our own recursive delete of it.
               // An instance registered in place keeps its folder: it is the user's (security review L4).
               // L-810: also when reims-ctl records another folder than Quince did: neither is deleted.
               const bool conflict = !wsm::runtime::instance_dir_conflict(vm).empty();
               if (ctx.runtime.reims_command(conflict ? wsm::runtime::delete_args(vm, true) : wsm::runtime::unregister_args(vm), &out) != 0)
                   return wsm::http::json_response(200, json{{"ok", false}, {"error", "reims-ctl couldn't delete " + name + "."}});
               std::error_code ec;
               std::filesystem::remove(wsm::runtime::in_place_mark(vm), ec);
               std::filesystem::remove(wsm::runtime::instance_dir_mark(vm), ec);
               if (!vm.is_default()) std::filesystem::remove_all(vm.config_dir(), ec);   // Quince's own per-instance folder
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
        if (auto w = move_wait()) return *w;
        if (ctx.jobs.serial_busy()) return busy_response();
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
           [&ctx, known, fail_with, name_of, path_of, move_wait, job = serial_job(ctx, fixed_kind("instance"), [&ctx](const HttpRequest& req, const json& j) {
               const auto vm = *wsm::runtime::vm_paths(ctx.root, j.at("name").get<std::string>());
               const MaintenanceMark mark(ctx.runtime, vm);   // security review DI2: the disk is read for hours
               if (auto refused = start_instance_job(ctx, vm, mark)) return wsm::http::json_response(200, *refused);
               const auto file = std::filesystem::path(j.at("file").get<std::string>());
               const RunTool tool = qemu_img_tool(ctx, std::chrono::hours(6));
               const wsm::runtime::Compact compact = [&tool](const std::filesystem::path& src, const std::filesystem::path& dst, std::string& err) {
                   std::string out;
                   if (tool("convert -c -O qcow2 \"" + src.string() + "\" \"" + dst.string() + "\"", out) == 0) return true;
                   err = "qemu-img couldn't compact the disk: " + out;
                   return false;
               };
               const std::string macos = wsm::runtime::instance_macos(vm);   // "unknown" travels as such (L-320)
               std::string err;
               if (!wsm::runtime::export_instance(vm, macos, file, compact, err)) return wsm::http::json_response(200, json{{"ok", false}, {"error", err}});
               return wsm::http::json_response(200, json{{"ok", true}, {"file", file.string()}});
           })](const HttpRequest& req, const json& j) {
        if (auto w = move_wait()) return *w;   // Linux: the export reads the disk while a move may switch its links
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
        if (auto full = space_refusal(ctx, *wsm::runtime::vm_paths(ctx.root, *name), file->parent_path(), 2)) return *full;
        return job(req, j);
    }, kDefault, true, false});

    // Import of a tar (into the instance's folder or "dir"), or in place: "dir" already holds the VM.
    const auto import_route = [&ctx, known, fail_with, name_of, path_of, register_checked, move_wait](bool in_place) {
        return [&ctx, known, fail_with, name_of, path_of, in_place, move_wait,
                job = serial_job(ctx, fixed_kind("instance"), [&ctx, in_place, path_of, register_checked](const HttpRequest& req, const json& j) {
                    const std::string name = j.at("name").get<std::string>();
                    // L-810: the name isn't registered (checked before), so a folder record left by a crash is stale:
                    // it must not become this import's default folder.
                    std::error_code dec;
                    std::filesystem::remove(wsm::runtime::instance_dir_mark(*wsm::runtime::vm_paths(ctx.root, name)), dec);
                    const auto dir = path_of(j, "dir").value_or(wsm::runtime::vm_paths(ctx.root, name)->vm_dir());
                    std::string err;
                    const RunTool tool = qemu_img_tool(ctx, std::chrono::minutes(2));
                    const wsm::runtime::ImageInfo info = [&tool](const std::filesystem::path& image, std::string& out, std::string& e) {
                        if (tool("info --output=json \"" + image.string() + "\"", out) == 0) return true;
                        e = "qemu-img couldn't check " + image.filename().string() + ": " + out;
                        return false;
                    };
                    const auto vm = *wsm::runtime::vm_paths(ctx.root, name);
                    // L-320: a new MAC and a free SSH port, as a new instance gets, never the source's.
                    if (!in_place && !wsm::runtime::import_instance(std::filesystem::path(j.at("file").get<std::string>()), name, dir, info,
                                                                    wsm::runtime::instance_ssh_port(ctx.root, vm), err,
                                                                    load_wsmac_config(wsmac_config_path()).max_disk_bytes))
                        return wsm::http::json_response(200, json{{"ok", false}, {"error", err}});
                    // L4: marked before it is registered, so its unregister can never delete the user's folder.
                    if (in_place && !wsm::runtime::mark_in_place(vm, err))
                        return wsm::http::json_response(200, json{{"ok", false}, {"error", err}});
                    // L-320: the export's macOS, as setup records it; none when the export doesn't name a known one.
                    // Final review I1: in place without wsmac-instance.json, a record already there (a T2 seed's) stays.
                    const auto macos = wsm::runtime::exported_macos(dir);
                    const bool keep_record = in_place && macos.empty();
                    std::error_code mec;
                    if (!keep_record) std::filesystem::remove(vm.config_dir() / "macos", mec);
                    if (!macos.empty()) {
                        std::filesystem::create_directories(vm.config_dir(), mec);
                        std::ofstream(vm.config_dir() / "macos") << macos << "\n";
                    }
                    // L-810: a folder other than vms/<name> is recorded before it is registered; vm_dir() reads it.
                    const bool own_folder = dir != std::filesystem::path(ctx.root) / "runtime" / "reims-ctl" / "vms" / name;
                    json result = own_folder && !wsm::runtime::record_instance_dir(vm, dir, err) ? json{{"ok", false}, {"error", err}}
                                                                                                  : register_checked(name, dir);
                    if (!result.value("ok", false)) {   // M7 (A1 review): nothing of the failed import stays (I1: nor its config folder)
                        std::error_code ec;
                        if (!keep_record) std::filesystem::remove(vm.config_dir() / "macos", ec);
                        std::filesystem::remove(wsm::runtime::instance_dir_mark(vm), ec);
                        if (in_place) {
                            std::filesystem::remove(wsm::runtime::in_place_mark(vm), ec);
                        } else {   // import_instance's own cleanup: the six members, then dir if now empty
                            for (const char* n : {"disk.qcow2", "opencore.qcow2", "OVMF_CODE.fd", "OVMF_VARS.fd", "vm.toml", "wsmac-instance.json"})
                                std::filesystem::remove(dir / n, ec);
                            std::filesystem::remove(dir, ec);
                        }
                        if (!vm.is_default()) std::filesystem::remove(vm.config_dir(), ec);   // only when now empty
                    }
                    return wsm::http::json_response(200, result);
                })](const HttpRequest& req, const json& j) {
            if (auto w = move_wait()) return *w;
            if (ctx.jobs.serial_busy()) return busy_response();
            const auto name = name_of(j);
            if (!name) return fail_with(400, "Bad Request", "Invalid instance name.");
            if (known(*name).listed) return fail_with(409, "Conflict", "An instance named " + *name + " already exists.");
            // M2: "dir" (required in place, optional for a tar) is absolute and never another folder
            // under the root's VM folders.
            const auto dir = path_of(j, "dir");
            if ((in_place || j.contains("dir")) && !dir) return fail_with(400, "Bad Request", "Give the full path of the instance's folder.");
            if (dir && !folder_allowed(ctx, *name, *dir))
                return fail_with(400, "Bad Request", "The instance's folder can't be another instance's folder in Quince's data folder.");
            if (in_place) {
                if (!toml_names(*dir / "vm.toml", *name))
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
    const auto qemu_img_tool = [&ctx] { return wsm::runtime::qemu_img_tool(ctx, std::chrono::hours(2)); };
    r.add({"GET", "/api/instances/snapshots", [&ctx, known, fail_with, qemu_img_tool, move_wait](const HttpRequest& req, const json& j) {
        if (auto w = move_wait()) return *w;
        const auto name = wsm::http::query_param(req.query, "name");
        if (!name || !wsm::runtime::valid_instance_name(*name)) return fail_with(400, "Bad Request", "Give an instance name.");
        if (!known(*name).listed) return fail_with(404, "Not Found", "No instance named " + *name + ".");
        if (wsm::runtime::running_instance(ctx.root) == name) return fail_with(409, "Conflict", "Stop " + *name + " first.");
        if (setup_busy(ctx, *wsm::runtime::vm_paths(ctx.root, *name))) return fail_with(409, "Conflict", "macOS is still being set up.");   // final review M7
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
        if (ctx.jobs.serial_busy()) return busy_response();   // M3: before qemu-img info
        const auto src = *wsm::runtime::vm_paths(ctx.root, *name);
        if (auto full = space_refusal(ctx, src, wsm::runtime::vm_paths(ctx.root, new_name)->vm_dir().parent_path(), 1)) return *full;
        return job(req, j);
    }, kDefault, true, false});
}

} // namespace wsm::runtime
