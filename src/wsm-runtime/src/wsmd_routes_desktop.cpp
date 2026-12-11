// quinced's desktop route group (P3): app windows, the stream and the UI settings. Moved from
// wsmd_routes.cpp by P1 A5a; built since P3 W7 (in quince-wayland, beside the streamer it drives).
// It registers none of the core routes (/api/apps, /api/apps/icon, /api/apps/install*,
// /api/apps/add-builtin, /api/apps/remove, /api/diagnostics/show stay in wsmd_routes.cpp; round 6 I3).
// /api/apps/import (host-side .app registration) is deleted (decision 15): a .app goes through
// POST /api/apps/install like any other file.
#include "wsm/wsmd_routes.hpp"
#include "wsmd_routes_internal.hpp"
#include "wsm/clipboard_bridge.hpp"
#include "wsm/window_sink.hpp"
#include "wsm/window_streamer.hpp"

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

void register_desktop_routes(wsm::http::ApiRouter& r, WsmdContext& ctx) {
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

    // UI-1: the Manager's theme ("system" follows the desktop) and accent ("system" or #rrggbb), and
    // (UI-B) its style ("fluent" or "orchard"), lines in runtime/config/theme. It is per-user UI
    // state, so not a quince.conf key. An older file without a style line reads as fluent.
    const auto theme_file = config / "theme";
    const auto read_theme = [theme_file] {
        json t{{"theme", "system"}, {"accent", "system"}, {"style", "fluent"}};
        std::ifstream in(theme_file);
        for (std::string line; std::getline(in, line);) {
            const auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            const auto k = line.substr(0, eq), v = line.substr(eq + 1);
            if (k == "theme" || k == "accent" || k == "style") t[k] = v;
        }
        return t;
    };
    const auto valid_accent = [](const std::string& v) {
        return v == "system" || (v.size() == 7 && v[0] == '#' && v.find_first_not_of("0123456789abcdefABCDEF", 1) == std::string::npos);
    };
    r.add({"GET", "/api/settings/theme", [read_theme](const HttpRequest& req, const json& j) {
        json t = read_theme();
        // shortcut: GNOME's default blue, not the desktop's accent-color setting; G1 reads the portal's Settings when it styles the Manager.
        t["accent_system"] = "#3584e4";
        return json_response(200, t);
    }, kDefault, true, false});
    r.add({"POST", "/api/settings/theme", [read_theme, valid_accent, theme_file, config](const HttpRequest& req, const json& j) {
        json t = read_theme();
        const auto take = [&](const char* key, const auto& ok) {
            const auto f = j.find(key);
            if (f == j.end()) return true;
            if (!f->is_string() || !ok(f->get<std::string>())) return false;
            std::string v = f->get<std::string>();
            for (auto& c : v) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            t[key] = v;
            return true;
        };
        const bool ok = take("theme", [](const std::string& v) { return v == "system" || v == "light" || v == "dark"; }) &&
                        take("accent", valid_accent) &&
                        take("style", [](const std::string& v) { return v == "fluent" || v == "orchard"; });
        if (!ok) return fail(400, "Choose a theme (system, light, dark), an accent (system or #rrggbb) and a style (fluent, orchard).");
        std::error_code ec;
        std::filesystem::create_directories(config, ec);
        std::ofstream(theme_file, std::ios::trunc) << "theme=" << t["theme"].get<std::string>() << "\naccent=" << t["accent"].get<std::string>()
                                                 << "\nstyle=" << t["style"].get<std::string>() << "\n";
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
}


// N1 (port rules, J5b) and D2 (USB) finish these beta.1 handlers, moved here verbatim by P1 A5a; they
// are not built until then (port_rules.hpp and usb_passthrough.hpp are their beta.1 imports).
#if 0
void register_port_usb_routes(wsm::http::ApiRouter& r, WsmdContext& ctx) {
    const Handler usb = [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        const std::string& method = req.method;
        const std::string& path = req.path;
        // These QMP devices last only for the current QEMU process.
        static std::string usb_vm_pid;
        static std::set<std::string> attached_usb;
        std::string pid = read_file_text(ctx.runtime.vm_dir() + "/qemu.pid");
        if (pid != usb_vm_pid) { attached_usb.clear(); usb_vm_pid = pid; }
        std::vector<wsm::runtime::UsbDevice> devices;
        if (!wsm::runtime::enumerate_usb(ctx.root, devices)) {
            resp = http_response(503, "Service Unavailable", "{\"ok\":false,\"error\":\"USB support is unavailable in this runtime.\"}");
        } else if (method == "GET") {
            json list = json::array();
            for (const auto& d : devices)
                list.push_back({{"bus", d.bus}, {"address", d.address}, {"product", d.product}, {"vendor", d.vendor},
                                {"kind", d.kind}, {"port", d.port},
                                {"attached", attached_usb.count(wsm::runtime::usb_device_id(d)) > 0}});
            resp = http_response(200, "OK", json{{"ok", true}, {"devices", list}}.dump());
        } else {
            // Body: {"bus","address","product"[,"vendor"]}; a wrong type is a 400 from the router.
            const long long bus_in = j.at("bus").get<long long>(), address_in = j.at("address").get<long long>(),
                            product_in = j.at("product").get<long long>(), vendor_in = j.value("vendor", 0x05acLL);
            const bool valid = bus_in >= 0 && bus_in <= 255 && address_in >= 0 && address_in <= 255 &&
                               product_in >= 0 && product_in <= 65535 && vendor_in >= 0 && vendor_in <= 65535;
            const unsigned bus = valid ? static_cast<unsigned>(bus_in) : 0, address = valid ? static_cast<unsigned>(address_in) : 0,
                           product = valid ? static_cast<unsigned>(product_in) : 0, vendor = valid ? static_cast<unsigned>(vendor_in) : 0;
            // Only a device the filter lists can be attached (usb_device_kind: never the host's
            // network adapters, hubs, input devices or disks). Its port keys the id, so a device
            // that re-enumerated (new address, same port) is still found attached.
            unsigned found = 0;
            wsm::runtime::UsbDevice target{bus, address, product, vendor, {}, {}};
            for (const auto& d : devices)
                if (d.bus == bus && d.address == address && d.product == product && d.vendor == vendor) { ++found; target = d; }
            const std::string id = wsm::runtime::usb_device_id(target);
            const std::string qid = wsm::runtime::usb_qom_id(target);
            bool attach = path == "/api/usb/attach";
            if (!valid || (found != 1 && attach) || pid.empty() ||
                std::filesystem::exists(ctx.runtime.current().setup_running()) ||
                (attach && attached_usb.count(id)) || (!attach && !attached_usb.count(id))) {
                resp = http_response(400, "Bad Request", "{\"ok\":false,\"error\":\"Device unavailable. Refresh the list and start macOS.\"}");
            } else {
                const std::string command = attach ? wsm::runtime::usb_host_add_command(target) :
                    "{\"execute\":\"device_del\",\"arguments\":{\"id\":\"" + qid + "\"}}";
                std::string result;
                wsm::core::QmpUnixClient qmp(ctx.runtime.qmp_socket());
                bool ok = qmp.execute(command, result, 10000) && result.find("\"return\"") != std::string::npos;
                if (!ok && attach) {
                    // Bus/address as QEMU's libusb backend sees them may still differ (a
                    // re-plugged phone): the one matching device by vendor and product id.
                    unsigned same = 0;
                    for (const auto& d : devices) if (d.vendor == vendor && d.product == product) ++same;
                    if (same == 1) {
                        const std::string by_id = "{\"execute\":\"device_add\",\"arguments\":{\"driver\":\"usb-host\",\"bus\":\"xhci.0\",\"id\":\"" + qid +
                            "\",\"vendorid\":" + std::to_string(vendor) + ",\"productid\":" + std::to_string(product) + "}}";
                        result.clear();
                        ok = qmp.execute(by_id, result, 10000) && result.find("\"return\"") != std::string::npos;
                    }
                }
                if (!ok) std::cerr << "[wsmd] USB " << (attach ? "attach" : "detach") << " failed: " << result << "\n";
                if (ok) { if (attach) attached_usb.insert(id); else attached_usb.erase(id); }
                resp = http_response(ok ? 200 : 409, ok ? "OK" : "Conflict", ok ? "{\"ok\":true}" :
                    "{\"ok\":false,\"error\":\"Could not connect the device. It may need a compatible WinUSB driver or be in use by Windows.\"}");
            }
        }
        return resp;
    };
    r.add({"GET", "/api/usb/devices", usb, kDefault, true, false});
    r.add({"POST", "/api/usb/attach", usb, kUsb, true, false});
    r.add({"POST", "/api/usb/detach", usb, kUsb, true, false});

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

    // B-5: manual port rules ([ports] rules). Every change holds port_rules_mutex(), so it never
    // interleaves with wsmacd applying the rules to a new QEMU (wsmd's supervise loop). A new rule
    // goes to the running QEMU first and is saved only when QEMU took it (or macOS is not running).
    const auto rule_json = [](const PortRule& pr) {
        return json{{"protocol", pr.udp ? "udp" : "tcp"}, {"host_port", pr.host_port}, {"guest_port", pr.guest_port}, {"lan", pr.lan}};
    };
    // The rules as saved, or why they can't be changed: a hand-edited [ports] rules with a bad
    // entry is never rewritten (that would drop the entry).
    const auto load_rules = [path_utf8, read_wsmacconfig](std::string& text, WsmacConfig& cfg) -> std::string {
        const auto path = wsmac_config_path();
        if (!read_wsmacconfig(path, text)) return "WSMac can't read " + path_utf8(path) + ".";
        cfg = parse_wsmac_config(text);
        for (const auto& w : cfg.warnings)
            if (w.rfind("ports.rules:", 0) == 0) return "Fix [ports] rules in .wsmacconfig first: " + w;
        return {};
    };
    const auto save_rules = [path_utf8, write_wsmacconfig](const std::string& text, const std::vector<PortRule>& rules) -> std::string {
        const auto path = wsmac_config_path();
        if (!write_wsmacconfig(path, set_wsmac_config_value(text, "ports", "rules", format_port_rules(rules))))
            return "WSMac can't write " + path_utf8(path) + ".";
        return {};
    };
    r.add({"GET", "/api/settings/ports", [rule_json](const HttpRequest& req, const json& j) {
        json rules = json::array();
        for (const auto& pr : load_wsmac_config(wsmac_config_path()).port_rules) rules.push_back(rule_json(pr));
        return wsm::http::json_response(200, json{{"rules", rules}});
    }, kDefault, true, false});
    r.add({"POST", "/api/settings/ports/add", [&ctx, load_rules, save_rules](const HttpRequest& req, const json& j) {
        auto fail = [](int status, const std::string& why) { return wsm::http::json_response(status, json{{"ok", false}, {"error", why}}); };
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
        std::string text;
        WsmacConfig cfg;
        if (const auto why = load_rules(text, cfg); !why.empty()) return fail(400, why);
        const auto automatic = ctx.forwarded_ports ? ctx.forwarded_ports() : std::vector<uint16_t>{};
        if (const auto why = port_rule_error(rule, cfg.port_rules, automatic, runtime_ssh_port(ctx.root), free); !why.empty())
            return fail(400, why);
        if ((rule.guest_port == 22 || rule.lan) && !confirmed)
            return wsm::http::json_response(409, json{{"ok", false}, {"needs_confirm", true},
                {"error", rule.lan ? "Devices on your network can reach this macOS service. Confirm to add the rule."
                                   : "This rule opens the macOS SSH server. Confirm to add the rule."}});
        auto& in_qemu = applied_forwards().of(ctx.runtime.pid());
        const auto applied = apply_port_rule(rule, hmp, free, in_qemu);
        if (applied && !applied->empty()) return fail(500, "QEMU did not take the rule: " + *applied);
        auto rules = cfg.port_rules;
        rules.push_back(rule);
        if (const auto why = save_rules(text, rules); !why.empty()) {
            if (applied) remove_port_rule(rule, hmp, in_qemu);   // not saved: not kept either
            return fail(500, why);
        }
        return wsm::http::json_response(200, json{{"ok", true}, {"applies", applied ? "now" : "next-start"}});
    }, kDefault, true, false});
    r.add({"POST", "/api/settings/ports/remove", [&ctx, load_rules, save_rules](const HttpRequest& req, const json& j) {
        auto fail = [](int status, const std::string& why) { return wsm::http::json_response(status, json{{"ok", false}, {"error", why}}); };
        const std::string proto = j.contains("protocol") && j["protocol"].is_string() ? j["protocol"].get<std::string>() : "";
        if ((proto != "tcp" && proto != "udp") || !j.contains("host_port") || !j["host_port"].is_number_integer())
            return fail(400, "Send the rule's protocol and host_port.");
        const auto host = j["host_port"].get<int64_t>();
        std::lock_guard<std::mutex> lock(port_rules_mutex());
        std::string text;
        WsmacConfig cfg;
        if (const auto why = load_rules(text, cfg); !why.empty()) return fail(400, why);
        auto rules = cfg.port_rules;
        const auto it = std::find_if(rules.begin(), rules.end(), [&](const PortRule& pr) { return pr.udp == (proto == "udp") && pr.host_port == host; });
        if (it == rules.end()) return fail(404, "There is no such rule.");
        const PortRule rule = *it;
        rules.erase(it);
        if (const auto why = save_rules(text, rules); !why.empty()) return fail(500, why);
        // Only a forward WSMac added to this QEMU (GL1); not running: nothing to close.
        remove_port_rule(rule, ctx.hmp ? ctx.hmp : runtime_hmp(ctx.runtime), applied_forwards().of(ctx.runtime.pid()));
        return wsm::http::json_response(200, json{{"ok", true}});
    }, kDefault, true, false});
}
#endif
} // namespace wsm::runtime
