// quinced's desktop route group (P3): app windows, the stream, UI settings, port rules and USB.
// Moved verbatim from wsmd_routes.cpp by P1 A5a; not built until P3.
// P3 brings back in WsmdContext: streamer, ui_scale_setting, apply_ui_scale, and (beta.1) hmp and
// port_probe for the port rules; compositor and clipboard were deleted in P0, so their uses go.
// It uses core helpers of wsmd_routes.cpp (serial_job, as_job, fixed_kind, find_app, qcode_field,
// json_escape_str, read_file_text, path_utf8, read_wsmacconfig, write_wsmacconfig), which P3 shares.
// /api/apps/import (host-side .app registration) is deleted by P3 W7 (decision 15).
#include "wsm/wsmd_routes.hpp"
#include "wsm/port_rules.hpp"
#include "wsm/qmp_unix.hpp"
#include "wsm/shell_integration.hpp"
#include "wsm/usb_passthrough.hpp"
#include "wsm/window_streamer.hpp"
#include "wsm/wsmac_config.hpp"

namespace wsm::runtime {
namespace {

std::string pick_macos_file_dialog() {
    std::string out;
    // Run GetOpenFileNameW on a dedicated STA thread so it never deadlocks wsmd's MTA thread
    std::thread sta_dlg([&]() {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        wchar_t file_buf[MAX_PATH * 4] = {};
        HWND owner = FindWindowW(wsm::product::kManagerWindowClass, nullptr);
        if (owner) SetForegroundWindow(owner);
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = owner;
        ofn.lpstrFilter = L"macOS Apps & Installers (*.dmg;*.pkg;*.zip;*.gz;*.tgz;*.mpkg)\0*.dmg;*.pkg;*.zip;*.gz;*.tgz;*.mpkg\0All Files (*.*)\0*.*\0";
        ofn.lpstrFile = file_buf;
        ofn.nMaxFile = MAX_PATH * 4;
        ofn.lpstrTitle = L"Select a macOS Application (.dmg, .pkg, .zip)";
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (GetOpenFileNameW(&ofn)) {
            int len = WideCharToMultiByte(CP_UTF8, 0, file_buf, -1, nullptr, 0, nullptr, nullptr);
            if (len > 1) {
                out.resize(static_cast<size_t>(len - 1));
                WideCharToMultiByte(CP_UTF8, 0, file_buf, -1, out.data(), len, nullptr, nullptr);
            }
        }
        if (SUCCEEDED(hr)) CoUninitialize();
    });
    sta_dlg.join();
    return out;
}

// The app's icon as PNG: the PNG payload stored inside the .ico written at import time.
std::string icon_png_cached(const std::string& root, const wsm::runtime::AppBundleInfo& info) {
    const std::string ico = wsm::runtime::app_icon_file(root, info.id, ".ico");
    if (ico.empty()) return {};
    if (!std::filesystem::exists(ico) && !info.icon_path.empty())
        wsm::runtime::convert_icns_to_ico(info.icon_path, ico);
    std::ifstream f(ico, std::ios::binary);
    if (!f) return {};
    std::string d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    auto p = d.find("\x89PNG");
    return p == std::string::npos ? std::string{} : d.substr(p);
}

std::string app_launch_kind(const json& j) { return "app-launch:" + j.at("id").get<std::string>(); }

} // namespace

void register_desktop_routes(wsm::http::ApiRouter& r, WsmdContext& ctx) {
    const Handler usb = [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        const std::string& method = req.method;
        const std::string& path = req.path;
        // These QMP devices last only for the current QEMU process.
        static std::string usb_vm_pid;
        static std::set<std::string> attached_usb;
        std::string pid = read_file_text(ctx.runtime.vm_dir() + "\\qemu.pid");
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
                std::filesystem::exists(ctx.root + "\\runtime\\config\\setup-running") ||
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
        return wsm::http::json_response(200, {{"enabled", !std::filesystem::exists(clipboard_off)}});
    }, kDefault, false, false});

    r.add({"POST", "/api/settings/clipboard", [&ctx, clipboard_off](const HttpRequest& req, const json& j) {
        const bool enabled = j.at("enabled").get<bool>();
        std::error_code ec;
        if (enabled) std::filesystem::remove(clipboard_off, ec);
        else {
            std::filesystem::create_directories(clipboard_off.parent_path(), ec);
            std::ofstream(clipboard_off) << "off\n";
        }
        const bool ok = std::filesystem::exists(clipboard_off) != enabled;
        if (ok) ctx.clipboard.set_enabled(enabled);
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

    r.add({"GET", "/api/settings/ui-scale", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        resp = http_response(200, "OK", "{\"setting\":\"" + ctx.ui_scale_setting() + "\",\"scale\":" +
                             std::to_string(static_cast<int>(std::lround(ctx.compositor.ui_scale() * 100))) +
                             ",\"windows\":" + std::to_string(static_cast<int>(std::lround(GetDpiForSystem() * 100.0 / 96))) + "}");
        return resp;
    }, kDefault, true, false});

    r.add({"POST", "/api/settings/ui-scale", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // Body {"setting":"auto"} or {"setting":100..300} in steps of 25.
        const json& setting = j.at("setting");
        const std::string value = setting.is_string() ? setting.get<std::string>() : std::string();
        const long long pct = setting.is_number_integer() ? setting.get<long long>() : 0;
        if (value == "auto" || (pct >= 100 && pct <= 300 && pct % 25 == 0)) {
            std::error_code uec;
            std::filesystem::create_directories(ctx.root + "\\runtime\\config", uec);
            std::ofstream(ctx.root + "\\runtime\\config\\ui-scale") << (value == "auto" ? "auto" : std::to_string(pct)) << "\n";
            ctx.apply_ui_scale();
            resp = http_response(200, "OK", "{\"ok\":true}");
        } else {
            resp = http_response(400, "Bad Request", "{\"ok\":false}");
        }
        return resp;
    }, kDefault, true, false});

    // UI-1: the Manager's theme ("system" follows Windows) and accent ("system" or #rrggbb), and
    // (UI-B) its style ("fluent" or "orchard"), lines in runtime\config\theme. It is per-user UI
    // state, so not a .wsmacconfig key. An older file without a style line reads as fluent.
    const auto theme_file = ctx.root + "\\runtime\\config\\theme";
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
        // The Windows accent: HKCU DWM AccentColor is 0xAABBGGRR. Fluent's default blue when unset.
        DWORD abgr = 0, size = sizeof(abgr);
        char hex[8] = "#005fb8";
        if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", RRF_RT_REG_DWORD, nullptr, &abgr, &size) == ERROR_SUCCESS)
            snprintf(hex, sizeof(hex), "#%02x%02x%02x", static_cast<unsigned>(abgr & 0xff), static_cast<unsigned>((abgr >> 8) & 0xff), static_cast<unsigned>((abgr >> 16) & 0xff));
        t["accent_system"] = hex;
        return wsm::http::json_response(200, t);
    }, kDefault, true, false});
    r.add({"POST", "/api/settings/theme", [read_theme, valid_accent, theme_file, &ctx](const HttpRequest& req, const json& j) {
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
        if (!ok) return wsm::http::json_response(400, json{{"ok", false}, {"error", "Choose a theme (system, light, dark), an accent (system or #rrggbb) and a style (fluent, orchard)."}});
        std::error_code ec;
        std::filesystem::create_directories(ctx.root + "\\runtime\\config", ec);
        std::ofstream(theme_file, std::ios::trunc) << "theme=" << t["theme"].get<std::string>() << "\naccent=" << t["accent"].get<std::string>()
                                                 << "\nstyle=" << t["style"].get<std::string>() << "\n";
        return wsm::http::json_response(200, json{{"ok", true}});
    }, kDefault, true, false});

    r.add({"POST", "/api/fs/open", serial_job(ctx, fixed_kind("fs-open"), [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // Finder at the Windows drives inside macOS (~/Windows/C, ~/Windows/D ...).
        std::string start_err;
        if (!ctx.share.enabled()) {
            resp = http_response(409, "Conflict", "{\"ok\":false,\"error\":\"Turn on Windows drives in macOS first.\"}");
        } else if (!ctx.runtime.ensure_running(start_err)) {
            resp = http_response(409, "Conflict", "{\"ok\":false,\"error\":\"" + json_escape_str(start_err) + "\"}");
        } else {
            std::thread([&ctx] {
                for (int i = 0; i < 60 && !ctx.streamer.watching(); ++i) Sleep(1000);
                if (ctx.streamer.watching()) ctx.streamer.reveal_windows_drives();
            }).detach();
            resp = http_response(200, "OK", "{\"ok\":true}");
        }
        return resp;
    }), kDefault, true, false});

    r.add({"POST", "/api/dialog/pick-app", as_job(ctx, fixed_kind("pick-app-dialog"), [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        std::string picked = pick_macos_file_dialog();
        if (picked.empty()) {
            resp = http_response(200, "OK", "{\"ok\":false,\"cancelled\":true}");
        } else {
            resp = http_response(200, "OK", "{\"ok\":true,\"path\":\"" + json_escape_str(picked) + "\"}");
        }
        return resp;
    }), kDefault, true, false});

    r.add({"POST", "/api/apps/import", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        const std::string app_path = j.at("path").get<std::string>();
        wsm::runtime::AppBundleInfo info;
        std::string imp_err;
        bool registered;
        { std::lock_guard<std::mutex> lock(ctx.apps_mu); registered = ctx.apps.register_app(app_path, info, imp_err); }
        if (registered) {
            std::string ico_out = wsm::runtime::app_icon_file(wsm::core::resolve_wsm_root(), info.id, ".ico");
            if (!info.icon_path.empty() && !ico_out.empty()) wsm::runtime::convert_icns_to_ico(info.icon_path, ico_out);
            std::string lnk;
            wsm::runtime::create_app_start_menu_shortcut(info.name, info.id, ico_out, lnk);
            resp = http_response(200, "OK", "{\"ok\":true,\"id\":\"" + json_escape_str(info.id) + "\",\"name\":\"" + json_escape_str(info.name) + "\"}");
        } else {
            resp = http_response(400, "Bad Request", "{\"ok\":false,\"error\":\"" + json_escape_str(imp_err) + "\"}");
        }
        return resp;
    }, kDefault, true, false});

    const Handler launch_job = serial_job(ctx, app_launch_kind, [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        ++ctx.foreground_requests;
        const std::string app_id = j.at("id").get<std::string>();
        wsm::runtime::AppBundleInfo info;
        if (!find_app(ctx, app_id, info)) {
            resp = http_response(404, "Not Found", "{\"ok\":false,\"error\":\"App not found\"}");
        } else {
            std::string start_err;
            // Opens the app inside the runtime; its windows then appear on the Windows desktop.
            // A paused runtime resumes instantly; a cold one boots, and the open is retried
            // in the background so this request returns at once.
            auto t0 = GetTickCount64();
            const bool was_running = ctx.runtime.status().state == wsm::runtime::RtState::Running;
            ctx.runtime.ensure_running(start_err);
            // Reconnect the window watcher only after a resume/boot. Doing it on every launch
            // dropped and re-created every open window (flicker) and slowed the launch.
            if (!was_running || !ctx.streamer.watching()) ctx.streamer.kick();
            std::string launch_err;
            bool sent = ctx.streamer.launch_app(info.id, launch_err);
            if (!sent) {
                std::string id = info.id;
                std::thread([&ctx, id] {
                    std::string e;
                    for (int i = 0; i < 60 && !ctx.streamer.launch_app(id, e); ++i) Sleep(3000);
                }).detach();
            }
            // Xcode with the default 5 GB: macOS runs out of memory while it indexes or builds
            // and Xcode quits. Point at Settings > Resources.
            std::string hint;
            if (info.id == "com.apple.dt.Xcode") {
                int cpus = 4; uint64_t mib = 5120;
                ctx.runtime.resources(cpus, mib);
                if (mib < 8192) hint = ",\"hint\":\"Xcode works best with at least 8 GB of memory for macOS. You can change this in Settings > Resources.\"";
            }
            resp = http_response(200, "OK",
                                 std::string("{\"ok\":true") + hint + ",\"dispatched\":" + (sent ? "true" : "false") +
                                 ",\"ms\":" + std::to_string(GetTickCount64() - t0) +
                                 ",\"runtime_state\":\"" + std::string(wsm::runtime::rt_state_name(ctx.runtime.status().state)) + "\"}");
        }
        return resp;
    });
    // An unknown app is answered at once; only a real launch becomes a job.
    r.add({"POST", "/api/apps/launch", [&ctx, launch_job](const HttpRequest& req, const json& j) {
        AppBundleInfo info;
        if (!find_app(ctx, j.at("id").get<std::string>(), info))
            return http_response(404, "Not Found", "{\"ok\":false,\"error\":\"App not found\"}");
        return launch_job(req, j);
    }, kDefault, true, false});

    // Apps whose quit macOS did not confirm (L-117): they keep running, e.g. behind a consent
    // prompt. [{"pid","bundle"}]. Force quit is the user's explicit choice and takes only a
    // listed pid.
    r.add({"GET", "/api/apps/quit-unconfirmed", [&ctx](const HttpRequest& req, const json& j) {
        json list = json::array();
        for (const auto& e : ctx.streamer.unconfirmed_quits()) list.push_back({{"pid", e.pid}, {"bundle", e.bundle}});
        return wsm::http::json_response(200, list);
    }, kDefault, false, false});

    r.add({"POST", "/api/apps/force-quit", [&ctx](const HttpRequest& req, const json& j) {
        const auto pid = j.find("pid");
        if (pid == j.end() || !pid->is_number_unsigned() || pid->get<uint64_t>() == 0 || pid->get<uint64_t>() > UINT32_MAX)
            return wsm::http::json_response(400, {{"ok", false}, {"error", "Invalid pid."}});
        std::string err;
        if (!ctx.streamer.force_quit(pid->get<uint32_t>(), err)) return wsm::http::json_response(409, {{"ok", false}, {"error", err}});
        return wsm::http::json_response(200, {{"ok", true}});
    }, kDefault, true, false});

    r.add({"POST", "/api/apps/check", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // The app was opened but no window came (#155): why, in words the user can act on.
        const std::string app_id = j.at("id").get<std::string>();
        wsm::runtime::AppBundleInfo info;
        if (!find_app(ctx, app_id, info)) {
            resp = http_response(404, "Not Found", "{\"ok\":false,\"error\":\"App not found\"}");
        } else {
            const std::string r = ctx.streamer.check_app(info.bundle_path);
            const std::string reason = r.substr(0, r.find(' '));
            const std::string detail = r.find(' ') == std::string::npos ? "" : r.substr(r.find(' ') + 1);
            std::string msg;
            if (reason == "running") msg = detail == "menu-bar" ? info.name + " is running in the macOS menu bar (it has no window)." : "";
            else if (reason == "arm64") msg = info.name + " is built only for Apple silicon Macs and can't run in WSMac's macOS.";
            else if (reason == "needs-macos") msg = info.name + " needs a newer macOS (" + detail.substr(0, detail.find(' ')) + ") than WSMac's runtime has.";
            else if (reason == "crashed") msg = info.name + " quit while starting (" + detail + "). It may need hardware or a macOS feature WSMac's runtime doesn't have.";
            else if (reason == "damaged") msg = info.name + " looks damaged (" + detail + "). Try adding it again from a fresh download.";
            else if (reason == "missing") msg = info.name + " is no longer installed in macOS. Add it again.";
            else if (reason == "unknown") msg = info.name + " didn't open a window. It may still be starting; try opening it again.";
            resp = http_response(200, "OK", "{\"ok\":true,\"reason\":\"" + json_escape_str(reason) + "\",\"message\":\"" + json_escape_str(msg) + "\"}");
        }
        return resp;
    }, kDefault, true, false});

    r.add({"GET", "/api/stream/status", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        resp = http_response(200, "OK", std::string("{\"watching\":") + (ctx.streamer.watching() ? "true" : "false") +
                             ",\"launching\":" + (ctx.streamer.launching() ? "true" : "false") +
                             ",\"setup_active\":" + (ctx.streamer.setup_active() ? "true" : "false") +
                             ",\"setup_needs_attention\":" + (ctx.streamer.setup_needs_attention() ? "true" : "false") +
                             ",\"windows\":" + std::to_string(ctx.streamer.window_count()) +
                             ",\"frames\":" + std::to_string(ctx.streamer.frames_presented()) +
                             ",\"transport\":\"" + (ctx.streamer.vnc_live() ? "vnc" : "screendump") + "\",\"latency_end\":\"commit\"}");
        return resp;
    }, kDefault, false, false});

    r.add({"GET", "/api/stream/latency", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        resp = http_response(200, "OK", ctx.streamer.latency_json());
        return resp;
    }, kDefault, true, false});

    r.add({"POST", "/api/stream/key", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // Diagnostics: body = QEMU qcode ("a", "ret"); pressed through the same path as a real key.
        const auto qcode = qcode_field(j);
        if (!qcode) return http_response(400, "Bad Request", "{\"ok\":false,\"error\":\"Invalid key.\"}");
        ctx.streamer.debug_key(*qcode);
        resp = http_response(200, "OK", "{\"ok\":true}");
        return resp;
    }, kDefault, true, false});

    r.add({"GET", "/api/stream/windows", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        resp = http_response(200, "OK", ctx.streamer.debug_json());
        return resp;
    }, kDefault, true, false});

    r.add({"POST", "/api/stream/dump", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // Body {"window_id"}: runtime window id. Saves the frame last presented for it (diagnostics).
        const json& id_field = j.at("window_id");
        if (!id_field.is_number_unsigned() || id_field.get<uint64_t>() > UINT32_MAX)
            return http_response(400, "Bad Request", "{\"ok\":false}");
        const uint32_t window_id = id_field.get<uint32_t>();
        std::string out = ctx.root + "\\cache\\tmp\\frame-" + std::to_string(window_id) + ".bmp";
        bool ok = ctx.streamer.debug_dump_frame(window_id, out);
        resp = http_response(ok ? 200 : 404, ok ? "OK" : "Not Found", std::string("{\"ok\":") + (ok ? "true" : "false") + "}");
        return resp;
    }, kDefault, true, false});

    r.add({"GET", "/api/windows", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // Built with nlohmann::json, so window titles are escaped (TD-19).
        json list = json::array();
        for (const auto& w : ctx.compositor.list_windows())
            list.push_back({{"id", w.window_id}, {"pid", w.pid}, {"title", w.title}, {"width", w.width},
                            {"height", w.height}, {"frames", w.frames_presented}});
        resp = wsm::http::json_response(200, list);
        return resp;
    }, kDefault, true, false});
}

} // namespace wsm::runtime
