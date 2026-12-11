// quinced's desktop route group (P3): app windows, the stream and the UI settings. Moved from
// wsmd_routes.cpp by P1 A5a; built since P3 W7 (in quince-wayland, beside the streamer it drives);
// USB passthrough since P3 D2.
// It registers none of the core routes (/api/apps, /api/apps/icon, /api/apps/install*,
// /api/apps/add-builtin, /api/apps/remove, /api/diagnostics/show stay in wsmd_routes.cpp; round 6 I3).
// /api/apps/import (host-side .app registration) is deleted (decision 15): a .app goes through
// POST /api/apps/install like any other file.
#include "wsm/wsmd_routes.hpp"
#include "wsmd_routes_internal.hpp"
#include "wsm/clipboard_bridge.hpp"
#include "wsm/conf_file.hpp"
#include "wsm/port_rules.hpp"
#include "wsm/share_policy.hpp"
#include "wsm/usb_passthrough.hpp"
#include "wsm/window_sink.hpp"
#include "wsm/window_streamer.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <atomic>
#include <cctype>
#include <cmath>
#include <memory>
#include <mutex>
#include <set>
#include <vector>

// Every handler has the router's (request, body) signature; many use neither.
#pragma GCC diagnostic ignored "-Wunused-parameter"

namespace wsm::runtime {

using wsm::http::HttpRequest;
using wsm::http::HttpResponse;
using wsm::http::json_response;
using json = nlohmann::json;
using namespace routes_internal;   // kDefault, find_app, qcode_field, as_job, serial_job, fixed_kind

namespace {

HttpResponse fail(int status, const std::string& why) { return json_response(status, {{"ok", false}, {"error", why}}); }

// No graphical session (CLI-only, an SSH login): what the routes that need a window answer.
HttpResponse no_display() { return fail(503, "no graphical session"); }

// The activation token from the launcher (xdg-activation, L4/W4): [A-Za-z0-9._:-]{1,256}, else "".
std::string activation_token(const json& j) {
    const auto it = j.find("activation_token");
    if (it == j.end() || !it->is_string()) return {};
    const std::string t = it->get<std::string>();
    if (t.empty() || t.size() > 256) return {};
    for (unsigned char c : t)
        if (!(std::isalnum(c) || c == '.' || c == '_' || c == ':' || c == '-')) return {};
    return t;
}

} // namespace

// N1 (B-5): manual port rules, [ports] rules in quince.conf. Every change holds port_rules_mutex(), so it
// never interleaves with quinced applying the rules to a new QEMU (the supervise loop's tick), and edits the
// file through update_conf_file (conf_mutex), so it never loses a concurrent settings write. A new rule
// goes to the running QEMU first and is saved only when QEMU took it (or macOS is not running). The body is
// untrusted: ports, protocol and lan are type-checked, port_rule_error refuses reserved, duplicate and busy
// host ports, and a rule open to the LAN or to the guest's SSH needs the user's confirm.
static void register_port_rules_routes(wsm::http::ApiRouter& r, WsmdContext& ctx) {
    const auto rule_json = [](const PortRule& pr) {
        return json{{"protocol", pr.udp ? "udp" : "tcp"}, {"host_port", pr.host_port}, {"guest_port", pr.guest_port}, {"lan", pr.lan}};
    };
    // The saved rules in text, or why they can't be changed: a hand-edited [ports] rules with a bad
    // entry is never rewritten (that would drop the entry).
    const auto parse_rules = [](const std::string& text, WsmacConfig& cfg) -> std::string {
        cfg = parse_wsmac_config(text);
        for (const auto& w : cfg.warnings)
            if (w.rfind("ports.rules:", 0) == 0) return "Fix [ports] rules in quince.conf first: " + w;
        return {};
    };
    const auto io_error = [](ConfResult res) {
        return res == ConfResult::CannotRead ? "Quince can't read " + wsmac_config_path().string() + "."
                                             : "Quince can't write " + wsmac_config_path().string() + ".";
    };
    r.add({"GET", "/api/settings/ports", [rule_json](const HttpRequest& req, const json& j) {
        json rules = json::array();
        for (const auto& pr : load_wsmac_config(wsmac_config_path()).port_rules) rules.push_back(rule_json(pr));
        return json_response(200, json{{"rules", rules}});
    }, kDefault, true, false});
    r.add({"POST", "/api/settings/ports/add", [&ctx, parse_rules, io_error](const HttpRequest& req, const json& j) {
        const auto port = [&](const char* k) -> uint16_t {
            if (!j.contains(k) || !j[k].is_number_integer()) return 0;
            const auto v = j[k].get<int64_t>();
            return v >= 1 && v <= 65535 ? static_cast<uint16_t>(v) : 0;
        };
        const std::string proto = j.contains("protocol") && j["protocol"].is_string() ? j["protocol"].get<std::string>() : "";
        if (proto != "tcp" && proto != "udp") return fail(400, "The protocol is tcp or udp.");
        if (j.contains("lan") && !j["lan"].is_boolean()) return fail(400, "lan is true or false.");
        const PortRule rule{proto == "udp", port("host_port"), port("guest_port"), j.value("lan", false)};
        if (!rule.host_port || !rule.guest_port) return fail(400, "Ports are numbers from 1 to 65535.");
        const bool confirmed = j.contains("confirm") && j["confirm"].is_boolean() && j["confirm"].get<bool>();
        const Hmp hmp = ctx.hmp ? ctx.hmp : runtime_hmp(ctx.runtime);
        const PortProbe free = ctx.port_probe ? ctx.port_probe : PortProbe(port_rule_free);
        std::lock_guard<std::mutex> lock(port_rules_mutex());
        auto& in_qemu = applied_forwards().of(ctx.runtime.pid());
        int status = 200;
        std::string why;
        json confirm_body;
        std::optional<std::string> applied;
        const auto saved = update_conf_file(wsmac_config_path(), [&](std::string& text) {
            WsmacConfig cfg;
            if (why = parse_rules(text, cfg); !why.empty()) { status = 400; return false; }
            const auto automatic = ctx.forwarded_ports ? ctx.forwarded_ports() : std::vector<uint16_t>{};
            if (why = port_rule_error(rule, cfg.port_rules, automatic, runtime_ssh_port(ctx.root), free); !why.empty()) { status = 400; return false; }
            if ((rule.guest_port == 22 || rule.lan) && !confirmed) {
                status = 409;
                why = rule.lan ? "Devices on your network can reach this macOS service. Confirm to add the rule."
                               : "This rule opens the macOS SSH server. Confirm to add the rule.";
                return false;
            }
            applied = apply_port_rule(rule, hmp, free, in_qemu);
            if (applied && !applied->empty()) { status = 500; why = "QEMU did not take the rule: " + *applied; return false; }
            cfg.port_rules.push_back(rule);
            text = set_wsmac_config_value(text, "ports", "rules", format_port_rules(cfg.port_rules));
            return true;
        });
        if (saved == ConfResult::Refused)
            return status == 409 ? json_response(409, json{{"ok", false}, {"needs_confirm", true}, {"error", why}}) : fail(status, why);
        if (saved != ConfResult::Saved) {
            if (applied) remove_port_rule(rule, hmp, in_qemu);   // not saved: not kept either
            return fail(500, io_error(saved));
        }
        return json_response(200, json{{"ok", true}, {"applies", applied ? "now" : "next-start"}});
    }, kDefault, true, false});
    r.add({"POST", "/api/settings/ports/remove", [&ctx, parse_rules, io_error](const HttpRequest& req, const json& j) {
        const std::string proto = j.contains("protocol") && j["protocol"].is_string() ? j["protocol"].get<std::string>() : "";
        if ((proto != "tcp" && proto != "udp") || !j.contains("host_port") || !j["host_port"].is_number_integer())
            return fail(400, "Send the rule's protocol and host_port.");
        const auto host = j["host_port"].get<int64_t>();
        std::lock_guard<std::mutex> lock(port_rules_mutex());
        int status = 200;
        std::string why;
        const auto saved = update_conf_file(wsmac_config_path(), [&](std::string& text) {
            WsmacConfig cfg;
            if (why = parse_rules(text, cfg); !why.empty()) { status = 400; return false; }
            auto& rules = cfg.port_rules;
            const auto it = std::find_if(rules.begin(), rules.end(), [&](const PortRule& pr) { return pr.udp == (proto == "udp") && pr.host_port == host; });
            if (it == rules.end()) { status = 404; why = "There is no such rule."; return false; }
            // Close the forward first, so the list never says closed while it is open. Only a forward Quince
            // added to this QEMU (GL1) is touched; macOS not running: nothing to close.
            if (!remove_port_rule(*it, ctx.hmp ? ctx.hmp : runtime_hmp(ctx.runtime), applied_forwards().of(ctx.runtime.pid()))) {
                status = 503;
                why = "Quince can't reach macOS to close the forward. The rule is kept; try again.";
                return false;
            }
            rules.erase(it);
            text = set_wsmac_config_value(text, "ports", "rules", format_port_rules(rules));
            return true;
        });
        if (saved == ConfResult::Refused) return fail(status, why);
        if (saved != ConfResult::Saved) return fail(500, io_error(saved));
        return json_response(200, json{{"ok", true}});
    }, kDefault, true, false});
}


void register_desktop_routes(wsm::http::ApiRouter& r, WsmdContext& ctx) {
    register_port_rules_routes(r, ctx);
    const std::filesystem::path config = std::filesystem::path(ctx.root) / "runtime" / "config";

    // Clipboard sharing with Mac apps (TD-35): on unless runtime/config/clipboard-off exists.
    const auto clipboard_off = config / "clipboard-off";
    r.add({"GET", "/api/settings/clipboard", [clipboard_off](const HttpRequest& req, const json& j) {
        return json_response(200, {{"enabled", clipboard_flag_on(clipboard_off)}});
    }, kDefault, false, false});
    r.add({"POST", "/api/settings/clipboard", [&ctx, clipboard_off](const HttpRequest& req, const json& j) {
        const bool enabled = j.at("enabled").get<bool>();
        const bool ok = set_clipboard_flag(clipboard_off, enabled);
        if (ok && ctx.clipboard_changed) ctx.clipboard_changed(enabled);   // quinced: streamer.set_clipboard_enabled
        return json_response(ok ? 200 : 500, {{"ok", ok}, {"enabled", enabled}});
    }, kDefault, true, false});

    // General > "Open .dmg and .pkg files with Quince" (beta.1's opt-in file-associations marker).
    const auto associations = config / "file-associations";
    r.add({"GET", "/api/settings/file-associations", [associations](const HttpRequest& req, const json& j) {
        return json_response(200, {{"enabled", std::filesystem::exists(associations)}});
    }, kDefault, false, false});
    r.add({"POST", "/api/settings/file-associations", [&ctx, associations](const HttpRequest& req, const json& j) {
        const bool enabled = j.at("enabled").get<bool>();
        if (ctx.file_associations && !ctx.file_associations(enabled))
            return fail(500, "Quince couldn't change the file associations.");
        std::error_code ec;
        if (enabled) {
            std::filesystem::create_directories(associations.parent_path(), ec);
            std::ofstream(associations, std::ios::trunc) << "on\n";
        } else {
            std::filesystem::remove(associations, ec);
        }
        const bool ok = std::filesystem::exists(associations) == enabled;
        return json_response(ok ? 200 : 500, {{"ok", ok}, {"enabled", enabled}});
    }, kDefault, true, false});

    // Display > "Mac app size": "auto" (GNOME's own scaling, 1 logical px per point) or 100..300 %.
    r.add({"GET", "/api/settings/ui-scale", [&ctx](const HttpRequest& req, const json& j) {
        const std::string setting = ui_scale_setting(ctx.root);
        return json_response(200, {{"setting", setting}, {"scale", static_cast<int>(std::lround(ui_scale_factor(setting) * 100))}});
    }, kDefault, true, false});
    r.add({"POST", "/api/settings/ui-scale", [&ctx, config](const HttpRequest& req, const json& j) {
        // Body {"setting":"auto"} or {"setting":100..300} in steps of 25.
        const json& setting = j.at("setting");
        const std::string value = setting.is_string() ? setting.get<std::string>() : std::string();
        const long long pct = setting.is_number_integer() ? setting.get<long long>() : 0;
        if (value != "auto" && !(pct >= 100 && pct <= 300 && pct % 25 == 0)) return json_response(400, {{"ok", false}});
        std::error_code ec;
        std::filesystem::create_directories(config, ec);
        std::ofstream(config / "ui-scale", std::ios::trunc) << (value == "auto" ? "auto" : std::to_string(pct)) << "\n";
        if (ctx.apply_ui_scale) ctx.apply_ui_scale();
        return json_response(200, {{"ok", true}});
    }, kDefault, true, false});

    // Finder at the shared folders inside macOS (~/Windows/<share>).
    r.add({"POST", "/api/fs/open", [&ctx, job = serial_job(ctx, fixed_kind("fs-open"), [&ctx](const HttpRequest& req, const json& j) {
        std::string start_err;
        if (!ctx.share.enabled()) return fail(409, "Turn on the shared folders in macOS first.");
        if (!ctx.runtime.ensure_running(start_err)) return fail(409, start_err);
        for (int i = 0; i < 60 && !ctx.streamer->watching(); ++i) std::this_thread::sleep_for(std::chrono::seconds(1));
        if (!ctx.streamer->watching()) return fail(409, "macOS is still starting. Try again in a minute.");
        ctx.streamer->reveal_windows_drives();
        return json_response(200, {{"ok", true}});
    })](const HttpRequest& req, const json& j) {
        if (!ctx.streamer || !ctx.desktop || !ctx.desktop()) return no_display();
        return job(req, j);
    }, kDefault, true, false});

    // Settings > Apps > Add: a host installer file, through the portal (quinced sets pick_app).
    r.add({"POST", "/api/dialog/pick-app", as_job(ctx, fixed_kind("pick-app-dialog"), [&ctx](const HttpRequest& req, const json& j) {
        const std::string picked = ctx.pick_app ? ctx.pick_app() : std::string();
        if (picked.empty()) return json_response(200, {{"ok", false}, {"cancelled", true}});
        return json_response(200, {{"ok", true}, {"path", picked}});
    }), kDefault, true, false});

    // {id, files?: [host paths, at most 32], activation_token?}. An unknown app is answered at once,
    // and so is a host without a display (before macOS is started). Single instance: a launch of an
    // app whose launch job still runs, with no files, joins that job (JobRunner key launch:<id>).
    // Not serial: two apps (or files for a running one) may open side by side; setup and a stop
    // still refuse it (L-106).
    const auto file_launches = std::make_shared<std::atomic<uint64_t>>(0);
    r.add({"POST", "/api/apps/launch", [&ctx, file_launches](const HttpRequest& req, const json& j) {
        const std::string id = j.at("id").get<std::string>();
        AppBundleInfo info;
        if (!find_app(ctx, id, info)) return fail(404, "App not found");
        std::vector<std::string> files;
        if (const auto f = j.find("files"); f != j.end()) {
            if (!f->is_array() || f->size() > 32) return fail(400, "files is a list of at most 32 paths.");
            for (const auto& p : *f) {
                if (!p.is_string()) return fail(400, "files is a list of at most 32 paths.");
                files.push_back(p.get<std::string>());   // each is checked by open_files (W6 rules)
            }
        }
        // The refusals without side effects first: only a launch that will run connects (W7 review M9).
        if (ctx.provisioner.busy()) return busy_response();
        if (ctx.jobs.running("vm-stop") || ctx.jobs.running("vm-terminate")) return fail(409, "macOS is shutting down. Try again when it has stopped.");
        if (!ctx.streamer || !ctx.desktop || !ctx.desktop()) return no_display();
        const std::string token = activation_token(j);
        const std::string kind = "launch:" + info.id + (files.empty() ? "" : ":" + std::to_string(++*file_launches));
        const uint64_t job = ctx.jobs.start(kind, [&ctx, info, files, token]() -> json {
            std::string err;
            const auto t0 = std::chrono::steady_clock::now();
            const bool was_running = ctx.runtime.status().state == RtState::Running;
            if (!ctx.runtime.ensure_running(err)) return {{"ok", false}, {"error", err}};
            // Reconnect the window watcher only after a resume or boot (every launch re-created every window).
            if (!was_running || !ctx.streamer->watching()) ctx.streamer->kick();
            // A cold boot: wait for macOS (at most 3 min) while QEMU runs.
            for (int i = 0; i < 180 && !ctx.guest_link.connected(); ++i) {
                const auto st = ctx.runtime.status().state;
                if (st != RtState::Running && st != RtState::Starting) break;
                std::this_thread::sleep_for(std::chrono::seconds(1));
            }
            const bool sent = ctx.streamer->launch_app(info.id, err, token);
            if (!files.empty()) ctx.streamer->open_files(info.id, files);
            json out{{"ok", true}, {"dispatched", sent},
                     {"ms", std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count()},
                     {"runtime_state", rt_state_name(ctx.runtime.status().state)}};
            // Xcode with the default memory: macOS runs out while it indexes or builds and Xcode quits.
            if (info.id == "com.apple.dt.Xcode") {
                int cpus = 4;
                uint64_t mib = 5120;
                ctx.runtime.resources(cpus, mib);
                if (mib < 8192) out["hint"] = "Xcode works best with at least 8 GB of memory for macOS. You can change this in Settings > Resources.";
            }
            return out;
        });
        if (job == 0) return busy_response();
        return json_response(202, {{"ok", true}, {"job", job}});
    }, kDefault, true, false});

    // Apps whose quit macOS did not confirm (L-117): they keep running, e.g. behind a consent
    // prompt. [{"pid","bundle"}]. Force quit is the user's explicit choice and takes only a listed pid.
    r.add({"GET", "/api/apps/quit-unconfirmed", [&ctx](const HttpRequest& req, const json& j) {
        json list = json::array();
        if (ctx.streamer)
            for (const auto& e : ctx.streamer->unconfirmed_quits()) list.push_back({{"pid", e.pid}, {"bundle", e.bundle}});
        return json_response(200, list);
    }, kDefault, false, false});
    r.add({"POST", "/api/apps/force-quit", [&ctx](const HttpRequest& req, const json& j) {
        const auto pid = j.find("pid");
        if (pid == j.end() || !pid->is_number_unsigned() || pid->get<uint64_t>() == 0 || pid->get<uint64_t>() > UINT32_MAX)
            return fail(400, "Invalid pid.");
        std::string err = "That app has no pending quit.";
        if (!ctx.streamer || !ctx.streamer->force_quit(pid->get<uint32_t>(), err)) return fail(409, err);
        return json_response(200, {{"ok", true}});
    }, kDefault, true, false});

    r.add({"POST", "/api/apps/check", [&ctx](const HttpRequest& req, const json& j) {
        // The app was opened but no window came (#155): why, in words the user can act on.
        AppBundleInfo info;
        if (!find_app(ctx, j.at("id").get<std::string>(), info)) return fail(404, "App not found");
        if (!ctx.streamer) return no_display();
        const std::string res = ctx.streamer->check_app(info.bundle_path);
        const auto sp = res.find(' ');
        const std::string reason = res.substr(0, sp), detail = sp == std::string::npos ? "" : res.substr(sp + 1);
        std::string msg;
        if (reason == "running") msg = detail == "menu-bar" ? info.name + " is running in the macOS menu bar (it has no window)." : "";
        else if (reason == "arm64") msg = info.name + " is built only for Apple silicon Macs and can't run in Quince's macOS.";
        else if (reason == "needs-macos") msg = info.name + " needs a newer macOS (" + detail.substr(0, detail.find(' ')) + ") than Quince's runtime has.";
        else if (reason == "crashed") msg = info.name + " quit while starting (" + detail + "). It may need hardware or a macOS feature Quince's runtime doesn't have.";
        else if (reason == "damaged") msg = info.name + " looks damaged (" + detail + "). Try adding it again from a fresh download.";
        else if (reason == "missing") msg = info.name + " is no longer installed in macOS. Add it again.";
        else if (reason == "unknown") msg = info.name + " didn't open a window. It may still be starting; try opening it again.";
        return json_response(200, {{"ok", true}, {"reason", reason}, {"message", msg}});
    }, kDefault, true, false});

    r.add({"GET", "/api/stream/status", [&ctx](const HttpRequest& req, const json& j) {
        WindowStreamer* s = ctx.streamer;
        return json_response(200, {{"watching", s && s->watching()}, {"launching", s && s->launching()},
                                   {"setup_active", s && s->setup_active()}, {"setup_needs_attention", s && s->setup_needs_attention()},
                                   {"windows", s ? s->window_count() : size_t{0}}, {"frames", s ? s->frames_presented() : uint64_t{0}},
                                   {"transport", s && s->vnc_live() ? "vnc" : "screendump"}, {"latency_end", "commit"}});
    }, kDefault, false, false});
    r.add({"GET", "/api/stream/latency", [&ctx](const HttpRequest& req, const json& j) {
        if (!ctx.streamer) return no_display();
        return HttpResponse{200, ctx.streamer->latency_json(), "application/json", {}};
    }, kDefault, true, false});
    r.add({"POST", "/api/stream/key", [&ctx](const HttpRequest& req, const json& j) {
        // Diagnostics: body = QEMU qcode ("a", "ret"); pressed through the same path as a real key.
        const auto qcode = qcode_field(j);
        if (!qcode) return fail(400, "Invalid key.");
        if (!ctx.streamer) return no_display();
        ctx.streamer->debug_key(*qcode);
        return json_response(200, {{"ok", true}});
    }, kDefault, true, false});
    r.add({"GET", "/api/stream/windows", [&ctx](const HttpRequest& req, const json& j) {
        return HttpResponse{200, ctx.streamer ? ctx.streamer->debug_json() : "[]", "application/json", {}};
    }, kDefault, true, false});
    r.add({"POST", "/api/stream/dump", [&ctx](const HttpRequest& req, const json& j) {
        // Body {"window_id"}: runtime window id. Saves the frame last presented for it (diagnostics).
        const json& id_field = j.at("window_id");
        if (!id_field.is_number_unsigned() || id_field.get<uint64_t>() > UINT32_MAX) return json_response(400, {{"ok", false}});
        const uint32_t window_id = id_field.get<uint32_t>();
        const auto out = std::filesystem::path(ctx.root) / "cache" / "tmp" / ("frame-" + std::to_string(window_id) + ".bmp");
        const bool ok = ctx.streamer && ctx.streamer->debug_dump_frame(window_id, out.string());
        return json_response(ok ? 200 : 404, {{"ok", ok}});
    }, kDefault, true, false});

    r.add({"GET", "/api/windows", [&ctx](const HttpRequest& req, const json& j) {
        // The Manager asking for the window list is a first need too (spec 9): connect when a display exists.
        if (ctx.desktop) ctx.desktop();
        // Built with nlohmann: titles and owners are guest strings (WSMac TD-19, TD-20).
        json list = json::array();
        if (ctx.streamer)
            for (const auto& w : ctx.streamer->windows())
                list.push_back({{"id", WindowStreamer::kIdBase | w.wid}, {"pid", w.pid}, {"title", w.owner.empty() ? w.bundle : w.owner},
                                {"owner", w.owner}, {"bundle", w.bundle}, {"width", w.w}, {"height", w.h}});
        return HttpResponse{200, list.dump(-1, ' ', false, json::error_handler_t::replace), "application/json", {}};
    }, kDefault, true, false});

    // P3 D2: USB passthrough through reims-ctl usb (decision 11), kept for the next start. Rows are
    // made at request time: the offered devices (usb_refusal, then usb_device_kind: never a hub,
    // input device, Bluetooth adapter, disk or host network adapter), then every choice reims-ctl
    // saved that no offered row matches (unplugged, or refused now), which can only be disconnected.
    struct UsbRow { json j; std::string arg; bool offered; UsbDevice d{}; };
    const auto usb_rows = [&ctx](std::vector<UsbRow>& rows) -> std::string {
        const std::filesystem::path sys(ctx.usb_sysfs);
        std::string listing;
        if (ctx.runtime.reims_command("usb " + ctx.runtime.current().name, &listing) != 0 || !reims_usb_listing_known(listing))
            return "Quince couldn't read the VM's USB devices from reims-ctl.";
        const auto chosen = reims_usb_chosen(listing);
        std::vector<UsbDeviceInfo> infos;
        std::set<std::string> inputs;
        std::set<uint32_t> net;
        // USB devices, host adapters or input devices not read whole: offer nothing (fail closed, review N2).
        bool usb_ok = false, input_ok = false, net_ok = false;
        infos = enumerate_usb_sysfs(sys / "bus" / "usb" / "devices", &usb_ok);
        inputs = input_usb_devices_sysfs(sys / "class" / "input", &input_ok);
        net = host_network_usb_ids_sysfs(sys / "class" / "net", &net_ok);
        const bool known = usb_ok && input_ok && net_ok;
        if (!known) infos.clear();
        std::vector<UsbDevice> offered;
        for (const auto& i : infos)
            if (usb_refusal(i, inputs).empty())
                if (const auto kind = usb_device_kind(i, net)) {
                    const UsbDevice d{i.bus, i.address, i.product, i.vendor, *kind, i.port};
                    offered.push_back(d);
                    rows.push_back({{{"id", usb_device_id(d)}, {"kind", d.kind}, {"vendor", d.vendor}, {"product", d.product},
                                     {"attached", usb_chosen(chosen, d)}, {"offered", true}, {"bus", d.bus}, {"address", d.address}, {"port", d.port}},
                                    reims_usb_args("", true, d)[3], true, d});
                }
        for (const auto& c : chosen) {
            if (std::any_of(offered.begin(), offered.end(), [&](const UsbDevice& d) { return usb_chosen({c}, d); })) continue;
            char ids[10];
            std::snprintf(ids, sizeof ids, "%04x:%04x", c.ids >> 16, c.ids & 0xFFFFu);
            const auto plugged = std::find_if(infos.begin(), infos.end(), [&](const UsbDeviceInfo& i) {
                return usb_vid_pid(i.vendor, i.product) == c.ids && (c.port.empty() || c.port == i.name);
            });
            std::string reason = !known ? "Quince couldn't read all of this computer's USB and input devices, so it offers none"
                               : plugged == infos.end() ? "not plugged in" : usb_refusal(*plugged, inputs);
            if (reason.empty()) reason = "Quince doesn't offer this kind of device";
            rows.push_back({{{"id", "chosen-" + std::string(ids) + (c.port.empty() ? "" : "-" + c.port)}, {"kind", ""}, {"vendor", c.ids >> 16},
                             {"product", c.ids & 0xFFFFu}, {"attached", true}, {"offered", false}, {"reason", reason}},
                            std::to_string(c.row), false});   // reims-ctl's row number: its ids or port may name several rows
        }
        return {};
    };
    r.add({"GET", "/api/usb/devices", [usb_rows](const HttpRequest& req, const json& j) {
        std::vector<UsbRow> rows;
        if (const auto why = usb_rows(rows); !why.empty()) return fail(502, why);
        json list = json::array();
        for (const auto& row : rows) list.push_back(row.j);
        return json_response(200, {{"ok", true}, {"devices", list}});   // beta.1's envelope: quince -l --usb reads it
    }, kDefault, false, false});   // polled every 2 s: not behind the exclusive routes
    // shortcut: each poll is a reims-ctl run and a runtime-log entry (every 2 s while Devices shows); read vm.toml's [[usb]] if the log grows too fast.
    for (const bool add : {true, false})
        r.add({"POST", add ? "/api/usb/attach" : "/api/usb/detach", [&ctx, usb_rows, add](const HttpRequest& req, const json& j) {
            const auto it = j.find("id");
            if (it == j.end() || !it->is_string()) return fail(400, "Send the device's id.");
            if (std::filesystem::exists(ctx.runtime.current().setup_running())) return fail(409, "macOS is still being set up.");
            std::vector<UsbRow> rows;
            if (const auto why = usb_rows(rows); !why.empty()) return fail(502, why);
            const auto row = std::find_if(rows.begin(), rows.end(), [&](const UsbRow& r) { return r.j.at("id") == *it && (r.offered || !add); });
            if (row == rows.end()) return fail(404, "No such USB device. Refresh the list.");
            const std::string vm = ctx.runtime.current().name;
            const bool running = ctx.runtime.pid() != 0;
            std::string out;
            const int rc = ctx.runtime.reims_command("usb " + vm + (add ? " --add " : " --remove ") + row->arg, &out);
            // reims-ctl exits 0 when it saved the choice but the device can't be opened (L-310), or
            // QMP failed now: then the attach is not done, and nothing may stay armed (review I1, I2).
            std::string why;
            for (const auto& [marker, say] : std::vector<std::pair<std::string, std::string>>{
                     {"can't be the guest's: ", ""}, {"attaching it now failed: ", ""},
                     {"stays the guest's until the VM stops: ", "it stays with macOS until macOS stops: "}})
                if (const auto at = out.find(marker); at != std::string::npos && why.empty()) why = say + out.substr(at + marker.size());
            if (rc != 0 && why.empty()) {   // reims-ctl's own error: its last line
                why = out;
                while (!why.empty() && (why.back() == '\n' || why.back() == ' ')) why.pop_back();
                if (why.rfind('\n') != std::string::npos) why = why.substr(why.rfind('\n') + 1);
                if (why.empty()) why = "reims-ctl failed";
            }
            if (why.empty()) return json_response(200, {{"ok", true}, {"applies", running ? "now" : "next-start"}});
            why = why.substr(0, why.find('\n'));
            if (add) {
                // Roll back the saved choice: by port, else by the row number in the list --add printed (a twin
                // shares the ids), else by the ids.
                std::string back = row->arg;
                if (row->d.port.empty())
                    for (const auto& c : reims_usb_chosen(out))
                        if (usb_chosen({c}, row->d)) { back = std::to_string(c.row); break; }
                if (ctx.runtime.reims_command("usb " + vm + " --remove " + back) != 0)
                    return fail(409, "macOS can't use the device: " + why + ". Quince couldn't take the choice back: it is still saved; "
                                     "disconnect it in the list.");
                return fail(409, "macOS can't use the device: " + why);
            }
            return fail(409, "Quince couldn't disconnect the device: " + why);
        }, std::chrono::seconds(30), true, false});
}


// D2's USB routes are in register_desktop_routes (through reims-ctl usb), N1's port-rules routes are
// register_port_rules_routes (above); the clipboard routes below are register_desktop_routes'.
#if 0
void register_port_usb_routes(wsm::http::ApiRouter& r, WsmdContext& ctx) {
    // D2: the beta.1 USB handler (raw QMP device_add, libusb list) is replaced by /api/usb/* in
    // register_desktop_routes, through reims-ctl usb.

    // Clipboard sharing with Mac apps (TD-35): on unless runtime\config\clipboard-off exists.
    const auto clipboard_off = std::filesystem::path(ctx.root) / "runtime" / "config" / "clipboard-off";
    r.add({"GET", "/api/settings/clipboard", [&ctx, clipboard_off](const HttpRequest& req, const json& j) {
        return wsm::http::json_response(200, {{"enabled", wsm::runtime::clipboard_flag_on(clipboard_off)}});
    }, kDefault, false, false});

    r.add({"POST", "/api/settings/clipboard", [&ctx, clipboard_off](const HttpRequest& req, const json& j) {
        const bool enabled = j.at("enabled").get<bool>();
        const bool ok = wsm::runtime::set_clipboard_flag(clipboard_off, enabled);
        if (ok && ctx.clipboard_changed) ctx.clipboard_changed(enabled);   // quinced: streamer.set_clipboard_enabled
        return wsm::http::json_response(ok ? 200 : 500, {{"ok", ok}, {"enabled", enabled}});
    }, kDefault, true, false});

}
#endif
} // namespace wsm::runtime
