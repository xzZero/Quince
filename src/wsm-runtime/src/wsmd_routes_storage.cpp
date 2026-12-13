// quinced's storage route group (P3 D1): the storage location move, the disk size and Free up
// space (docs/superpowers/specs/2026-12-08-dynamic-resources-design.md, section 8). Moved from
// the P4 file wsmd_routes_instances.cpp (where P1 A5a had parked them) and ported to Linux.
// Checks answer 400/409 before a job starts.
#include "wsm/wsmd_routes.hpp"
#include "wsmd_routes_internal.hpp"

#include "wsm/resource_change.hpp"
#include "wsm/runtime_storage.hpp"
#include "wsm/share_policy.hpp"
#include "wsm/storage_move.hpp"
#include "wsm/vm_paths.hpp"
#include "wsm/vm_toml.hpp"
#include "wsm/wsmac_config.hpp"

#include <filesystem>
#include <fstream>

namespace wsm::runtime {

using wsm::http::HttpRequest;
using wsm::http::HttpResponse;
using json = nlohmann::json;
using namespace routes_internal;   // kDefault, busy_response

void register_storage_routes(wsm::http::ApiRouter& r, WsmdContext& ctx, GuestCommand guest_command) {
    using namespace std::chrono_literals;
    namespace fs = std::filesystem;
    const auto refuse = [](int status, const std::string& why) { return wsm::http::json_response(status, json{{"ok", false}, {"error", why}}); };
    // M1: a storage move in progress (or a damaged record of one) holds every disk change, as it holds starts.
    const auto move_wait = [&ctx]() -> std::optional<HttpResponse> {
        const auto why = move_block_reason(fs::path(ctx.root));
        if (why.empty()) return std::nullopt;
        return wsm::http::json_response(409, json{{"ok", false}, {"error", why}});
    };
    const auto share_roots = [&ctx] {
        const fs::path root(ctx.root);
        std::vector<fs::path> out;
        for (const auto& e : load_shares(root)) out.push_back(e.path);
        out.push_back(default_share_folder(root));
        return out;
    };
    // The live WebDAV learns a move's folders at once; share_protected_paths adds them at startup.
    const auto protect = [&ctx](const std::vector<fs::path>& extra) {
        auto p = ctx.share.protected_paths();
        p.insert(p.end(), extra.begin(), extra.end());
        ctx.share.set_protected_paths(std::move(p));
    };
    // Auto-update: like as_job, nothing starts while an update is applied (the restart would end it); the check and
    // the start run under update_gate.
    const auto updating = [&ctx]() -> std::optional<HttpResponse> {
        if (const auto why = ctx.runtime.start_block(); !why.empty()) return wsm::http::json_response(409, json{{"ok", false}, {"error", why}});
        return std::nullopt;
    };
    const auto serial_controlled = [&ctx, updating](const char* kind, std::function<json(JobControl&)> work) {
        std::lock_guard<std::mutex> gate(ctx.update_gate);
        if (auto u = updating()) return *u;
        if (ctx.provisioner.busy()) return busy_response();
        const auto id = ctx.jobs.start_controlled(kind, std::move(work), true);
        if (id == 0) return busy_response();
        return wsm::http::json_response(202, {{"ok", true}, {"job", id}});
    };
    const auto running_here = [&ctx] { return running_instance(ctx.root); };
    const auto free_bytes = real_move_env().free_bytes;   // of the drive holding a path (or its nearest parent)

    r.add({"POST", "/api/vm/compact", [&ctx](const HttpRequest&, const json&) {
        // Settings > Free up space: done the next time no Mac app is open for a few minutes.
        std::ofstream(fs::path(ctx.root) / "runtime" / "config" / "compact-pending") << "asked\n";
        return wsm::http::json_response(200, json{{"ok", true}, {"scheduled", true}});
    }, kDefault, true, false});

    r.add({"GET", "/api/settings/storage", [&ctx, running_here, free_bytes](const HttpRequest&, const json&) {
        const fs::path root(ctx.root);
        const auto path = runtime_storage_path(root);
        json move = nullptr;
        if (const auto jn = read_move_journal(root))
            move = {{"state", jn->at("state")}, {"from", jn->value("from", "")}, {"to", jn->at("to")},
                    {"proven", jn->value("proven", false)}, {"old_copy_bytes", jn->value("old_copy_bytes", 0ull)}};
        // Instances registered outside the storage (imported in place) are not moved.
        json not_moved = json::array();
        std::string out;
        if (ctx.runtime.list_vms(out)) {
            const auto at = out.find('[');   // reims-ctl may print notes before its JSON
            const auto list = at == std::string::npos ? json() : json::parse(out.substr(at), nullptr, false);
            const auto vms = (root / "runtime" / "reims-ctl" / "vms").lexically_normal();
            if (list.is_array())
                for (const auto& v : list)
                    if (v.is_object() && v.contains("dir") && v["dir"].is_string() &&
                        fs::path(v["dir"].get<std::string>()).lexically_normal().parent_path() != vms)
                        not_moved.push_back(v.value("name", ""));
        }
        const auto running = running_here();
        return wsm::http::json_response(200, json{{"ok", true}, {"path", path.string()}, {"used_bytes", storage_used_bytes(root)},
                                                  {"free_bytes", free_bytes(path)}, {"running", running ? json(*running) : json(nullptr)},
                                                  {"move", move}, {"not_moved", not_moved}});
    }, 30s, true, false});

    // Checks a destination and starts the serial move job (202 with its id), or the refusal.
    // shortcut: start_move's busy/running checks can race a setup or VM start while the folder dialog is open; move them into an exclusive re-check if it bites.
    const auto start_move = [&ctx, refuse, share_roots, protect, serial_controlled, running_here](const fs::path& dest) {
        const fs::path root(ctx.root);
        if (const auto running = running_here()) return refuse(409, one_vm_message(*running));
        if (std::filesystem::exists(move_journal_path(root)))
            return refuse(409, read_move_journal(root) ? "A storage move is already in progress. Resume it or roll it back." : kMoveJournalDamaged);
        if (const auto why = check_move_destination(root, dest, share_roots(), real_move_env()); !why.empty())
            return refuse(400, why);
        return serial_controlled("storage-move", [&ctx, dest, share_roots, protect](JobControl& c) -> json {
            const fs::path root(ctx.root);
            protect({dest.lexically_normal() / "Quince-Runtime", runtime_storage_path(root)});
            return move_storage(root, dest, share_roots(), real_move_env(), &c);
        });
    };
    // W7 / final review M4: with no destination the portal's picker runs in its own (non-serial) job, as
    // add-folder's does, so setup and VM jobs never wait on an open dialog. Its result is the move's
    // start: {"ok":true,"job":<move job>} (the Manager follows it), a refusal, or cancelled.
    const auto pick_then_move = as_job(ctx, fixed_kind("storage-dialog"), [&ctx, start_move](const HttpRequest&, const json&) {
        const auto s = ctx.pick_storage ? ctx.pick_storage() : ctx.pick_folder ? ctx.pick_folder() : std::string();
        if (s.empty()) return wsm::http::json_response(200, json{{"ok", false}, {"cancelled", true}});
        return start_move(fs::path(s));
    });
    r.add({"POST", "/api/settings/storage/move", [updating, refuse, start_move, pick_then_move, running_here](const HttpRequest& req, const json& j) {
        if (auto u = updating()) return *u;
        // D1: a location per instance and external drives come later, as these optional fields.
        if (j.contains("instance") || j.contains("allow_removable")) return refuse(400, "Not supported yet.");
        if (!j.contains("destination")) {
            if (const auto running = running_here()) return refuse(409, one_vm_message(*running));
            return pick_then_move(req, j);
        }
        if (!j["destination"].is_string() || j["destination"].get<std::string>().empty()) return refuse(400, "destination must be a folder path.");
        return start_move(fs::path(j["destination"].get<std::string>()));
    }, kDefault, true, false});

    r.add({"POST", "/api/settings/storage/move/resume", [&ctx, updating, refuse, protect, serial_controlled, running_here](const HttpRequest&, const json&) {
        if (auto u = updating()) return *u;
        const fs::path root(ctx.root);
        const auto jn = read_move_journal(root);
        if (!jn || jn->at("state") == "switched") return refuse(409, "There is no unfinished storage move.");
        if (const auto running = running_here()) return refuse(409, one_vm_message(*running));
        protect(move_protected_paths(root));
        return serial_controlled("storage-move", [&ctx](JobControl& c) {
            return resume_move(fs::path(ctx.root), real_move_env(), &c);
        });
    }, kDefault, true, false});

    r.add({"POST", "/api/settings/storage/move/rollback", [&ctx, updating, refuse, serial_controlled](const HttpRequest&, const json&) {
        if (auto u = updating()) return *u;
        const auto jn = read_move_journal(fs::path(ctx.root));
        if (!jn || (jn->at("state") != "copying" && jn->at("state") != "copied" && jn->at("state") != "switching"))
            return refuse(409, "Only a move that has not switched to the new location can be rolled back.");
        return serial_controlled("storage-move", [&ctx](JobControl&) { return rollback_move(fs::path(ctx.root)); });
    }, kDefault, true, false});

    r.add({"POST", "/api/settings/storage/cleanup", [&ctx, updating, refuse, serial_controlled](const HttpRequest&, const json&) {
        if (auto u = updating()) return *u;
        const auto jn = read_move_journal(fs::path(ctx.root));
        if (!jn || jn->at("state") != "switched") return refuse(409, "There is no old copy to delete.");
        if (!jn->value("proven", false)) return refuse(409, "Start macOS once from the new location first.");
        return serial_controlled("storage-cleanup", [&ctx](JobControl&) { return cleanup_move(fs::path(ctx.root)); });
    }, kDefault, true, false});

    const auto selected_disk = [&ctx] { return ctx.runtime.current().vm_dir() / "disk.qcow2"; };
    const auto drive_free = [&ctx, free_bytes](const fs::path& dir) {
        std::error_code ec;
        return free_bytes(fs::exists(dir, ec) ? dir : runtime_storage_path(fs::path(ctx.root)));
    };

    r.add({"GET", "/api/settings/disk", [&ctx, guest_command, selected_disk, drive_free, running_here](const HttpRequest&, const json&) {
        const auto vm = ctx.runtime.current();
        const auto disk = selected_disk();
        std::error_code ec;
        const uint64_t virt = qcow2_virtual_size(disk).value_or(0);
        uint64_t file = fs::file_size(disk, ec);
        if (ec) file = 0;
        const bool running = running_here() == vm.name;
        // D4: the guest's own numbers while it is connected; the file's size is a lower bound.
        std::optional<uint64_t> guest_used;
        std::string out;
        if (running && guest_command("df -k /System/Volumes/Data", &out) == 0) guest_used = parse_df_used(out);
        const uint64_t used = guest_used.value_or(file);
        return wsm::http::json_response(200, json{
            {"ok", true}, {"instance", vm.name}, {"virtual_bytes", virt}, {"file_bytes", file}, {"used_bytes", used},
            {"used_source", guest_used ? "guest" : "host"}, {"nearly_full", disk_nearly_full(used, virt)},
            {"host_free_bytes", drive_free(vm.vm_dir())},
            {"max_bytes", load_wsmac_config(wsmac_config_path()).max_disk_bytes}, {"running", running},
            {"grow_pending", fs::exists(vm.vm_dir() / "disk-grow-pending", ec)},
            {"grow_failed", fs::exists(vm.vm_dir() / "disk-grow-failed", ec)}});
    }, 30s, false, false});

    r.add({"POST", "/api/settings/disk", [&ctx, updating, refuse, selected_disk, drive_free, running_here, move_wait](const HttpRequest&, const json& j) {
        std::lock_guard<std::mutex> gate(ctx.update_gate);   // held to the job's start, like as_job
        if (auto u = updating()) return *u;
        if (auto w = move_wait()) return *w;
        if (!j.contains("size_gib") || !j["size_gib"].is_number_integer() || j["size_gib"].get<long long>() <= 0 ||
            j["size_gib"].get<long long>() > (1ll << 26))
            return refuse(400, "size_gib must be a whole number of GB.");
        if (j.contains("restart") && !j["restart"].is_boolean()) return refuse(400, "restart must be true or false.");
        const bool restart = j.value("restart", false);
        const auto vm = ctx.runtime.current();
        std::error_code ec;
        if (fs::exists(vm.setup_running(), ec)) return refuse(409, "macOS is still being set up.");
        const auto virt = qcow2_virtual_size(selected_disk());
        if (!virt) return refuse(409, "The macOS disk wasn't found.");
        const uint64_t bytes = static_cast<uint64_t>(j["size_gib"].get<long long>()) << 30;
        if (const auto why = disk_grow_error(*virt, bytes, load_wsmac_config(wsmac_config_path()).max_disk_bytes); !why.empty())
            return refuse(400, why);
        if (running_here() == vm.name && !restart) return refuse(409, "Stop macOS first, or let Quince restart it.");
        if (ctx.provisioner.busy()) return busy_response();
        uint64_t file = fs::file_size(selected_disk(), ec);
        if (ec) file = 0;
        // D4: allowed, but the drive could fill up before macOS does, which pauses macOS.
        const bool overcommit = bytes - file > drive_free(vm.vm_dir());
        const std::string name = vm.name;
        const auto id = ctx.jobs.start("disk-resize", [&ctx, bytes, restart, overcommit, name] {
            RestartSteps s;
            s.running = [&ctx, name] { return running_instance(ctx.root) == name; };
            s.stop = [&ctx](std::string& e) { return ctx.runtime.shutdown(e); };
            s.apply = [&ctx, bytes](std::string& e) { return ctx.runtime.grow_disk(bytes, e); };
            s.undo = [](std::string&) { return true; };   // a failed grow changed nothing
            s.start = [&ctx](std::string& e) { return ctx.runtime.ensure_running(e); };
            json out = apply_change(s, restart);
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
