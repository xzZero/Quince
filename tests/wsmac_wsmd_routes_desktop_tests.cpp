// The desktop (P3) route group's checks, moved unchanged from wsmac_wsmd_routes_tests.cpp by P1 A5a (its routes
// moved to src/wsm-runtime/src/wsmd_routes_desktop.cpp). Not built: in QUINCE_TESTS_NOT_PORTED until
// P3 builds the group. The blocks ran inside that file's run(): they use its fixture (root_path,
// root, router, ctx, H, json_ct, text_ct, host, token, runtime, provisioner, installer, jobs,
// req, with); P3 gives this file the same fixture, on WsmdContext as it is then.
// Their Windows values (USERPROFILE, GetCurrentProcessId, Sleep, C:\ paths) are ported with them.
#include "wsm/api_router.hpp"
#include "wsm/wsmd_routes.hpp"
#include "wsm/port_rules.hpp"
#include "wsm/ssh_port.hpp"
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

static int run_desktop_checks(/* the run() fixture of wsmac_wsmd_routes_tests.cpp */) {
    namespace fs = std::filesystem;
    {   // alpha integration (desktop routes): not guest-reachable.
        const Headers guest = {{"host", "10.0.2.2:" + std::to_string(wsm::product::kApiPort)},
                               {"authorization", "Bearer " + token}, {"content-type", "application/json"}};
        for (const char* p : {"/api/settings/clipboard", "/api/settings/ui-scale", "/api/settings/theme"})
            CHECK(router.dispatch(req("GET", p, guest)).status == 403);
        for (const char* p : {"/api/settings/clipboard", "/api/settings/ui-scale", "/api/settings/theme"})
            CHECK(router.dispatch(req("POST", p, guest, "{}")).status == 403);
    }
    CHECK(router.dispatch(req("POST", "/api/settings/ui-scale", with(H, text_ct), "150")).status == 415);            // old text body
    CHECK(router.dispatch(req("POST", "/api/settings/ui-scale", with(H, json_ct), R"({"setting":"huge"})")).status == 400);
    CHECK(router.dispatch(req("POST", "/api/settings/ui-scale", with(H, json_ct), R"({"setting":130})")).status == 400);
    CHECK(router.dispatch(req("POST", "/api/settings/ui-scale", with(H, json_ct), R"({"setting":150})")).status == 200);
    CHECK(ui_scale_applied == 1);
    {   // UI-1 theme: defaults, round trip, and a bad value leaves the file alone.
        const auto theme = [&] { return nlohmann::json::parse(router.dispatch(req("GET", "/api/settings/theme", H)).body); };
        auto t = theme();
        CHECK(t.at("theme") == "system" && t.at("accent") == "system");                                   // theme_default
        const std::string sys = t.at("accent_system").get<std::string>();
        CHECK(sys.size() == 7 && sys[0] == '#' && sys.find_first_not_of("0123456789abcdef", 1) == std::string::npos);
        CHECK(router.dispatch(req("POST", "/api/settings/theme", with(H, json_ct), R"({"theme":"dark","accent":"#3FB6FF"})")).status == 200);
        t = theme();
        CHECK(t.at("theme") == "dark" && t.at("accent") == "#3fb6ff");                                    // theme_round_trip
        CHECK(router.dispatch(req("POST", "/api/settings/theme", with(H, json_ct), R"({"theme":"light"})")).status == 200);
        CHECK(theme().at("theme") == "light" && theme().at("accent") == "#3fb6ff");                       // a missing field is kept
        for (const char* bad : {R"({"theme":"blue"})", R"({"accent":"#12345"})", R"({"accent":"#gggggg"})", R"({"theme":1})"})
            CHECK(router.dispatch(req("POST", "/api/settings/theme", with(H, json_ct), bad)).status == 400);  // theme_rejects_bad
        CHECK(theme().at("theme") == "light" && theme().at("accent") == "#3fb6ff");
        // UI-B style: fluent by default, orchard round trip, anything else refused.
        CHECK(theme().at("style") == "fluent");                                                           // style_default
        CHECK(router.dispatch(req("POST", "/api/settings/theme", with(H, json_ct), R"({"style":"orchard"})")).status == 200);
        t = theme();
        CHECK(t.at("style") == "orchard" && t.at("theme") == "light" && t.at("accent") == "#3fb6ff");     // style_round_trip
        for (const char* bad : {R"({"style":"aqua"})", R"({"style":true})", R"({"style":""})"})
            CHECK(router.dispatch(req("POST", "/api/settings/theme", with(H, json_ct), bad)).status == 400);  // style_rejects_bad
        CHECK(theme().at("style") == "orchard");
        CHECK(router.dispatch(req("POST", "/api/settings/theme", with(H, json_ct), R"({"accent":"system"})")).status == 200);
        CHECK(theme().at("style") == "orchard");                                                          // a missing style is kept
    }
    CHECK(router.dispatch(req("POST", "/api/settings/auto-start", with(H, json_ct), R"({"enabled":"yes"})")).status == 400);
    CHECK(router.dispatch(req("POST", "/api/settings/auto-start", with(H, json_ct), R"({})")).status == 400);
    CHECK(router.dispatch(req("GET", "/api/apps/icon?id=%zz", H)).status == 400);                               // TD-02 regression
    CHECK(router.dispatch(req("GET", "/ui/..%2Findex.html", {{"host", host}})).status == 404);
    CHECK(router.dispatch(req("GET", "/ui/..%2F..%2F..%2Fsecret.txt", {{"host", host}})).status == 404);
    CHECK(router.dispatch(req("GET", "/ui/C:%5Cwindows%5Cwin.ini", {{"host", host}})).status == 404);           // TD-47
    CHECK(router.dispatch(req("GET", "/ui/%2Fwindows%2Fwin.ini", {{"host", host}})).status == 404);
    CHECK(router.dispatch(req("POST", "/api/apps/launch", with(H, json_ct), R"({"id":"com.example.none"})")).status == 404);
    CHECK(router.dispatch(req("POST", "/api/apps/launch", with(H, json_ct), R"({"id":7})")).status == 400);
    CHECK(router.dispatch(req("POST", "/api/stream/key", with(H, json_ct), R"({"qcode":"A; rm"})")).status == 400);
    CHECK(router.dispatch(req("POST", "/api/stream/dump", with(H, json_ct), R"({"window_id":-1})")).status == 400);
    // L-117: quits macOS did not confirm are listed; force quit takes only a listed pid.
    auto pending_quits = router.dispatch(req("GET", "/api/apps/quit-unconfirmed", H));
    CHECK(pending_quits.status == 200 && pending_quits.body == "[]");
    CHECK(router.dispatch(req("POST", "/api/apps/force-quit", with(H, json_ct), R"({"pid":123})")).status == 409);
    CHECK(router.dispatch(req("POST", "/api/apps/force-quit", with(H, json_ct), R"({"pid":"123"})")).status == 400);
    CHECK(router.dispatch(req("POST", "/api/apps/force-quit", with(H, json_ct), R"({"pid":0})")).status == 400);
    // E6 (TD-35): the clipboard toggle, kept as runtime\config\clipboard-off.
    const auto clip_off = root_path / "runtime" / "config" / "clipboard-off";
    CHECK(nlohmann::json::parse(router.dispatch(req("GET", "/api/settings/clipboard", H)).body).at("enabled") == true);
    CHECK(router.dispatch(req("POST", "/api/settings/clipboard", with(H, json_ct), R"({"enabled":false})")).status == 200);
    CHECK(std::filesystem::exists(clip_off));
    CHECK(nlohmann::json::parse(router.dispatch(req("GET", "/api/settings/clipboard", H)).body).at("enabled") == false);
    CHECK(router.dispatch(req("POST", "/api/settings/clipboard", with(H, json_ct), R"({"enabled":true})")).status == 200);
    CHECK(!std::filesystem::exists(clip_off));
    CHECK(router.dispatch(req("POST", "/api/settings/clipboard", with(H, json_ct), R"({"enabled":"no"})")).status == 400);
    auto wins = router.dispatch(req("GET", "/api/windows", H));
    CHECK(wins.status == 200 && nlohmann::json::parse(wins.body).is_array());                                  // valid JSON array
    for (const auto& [name, value] : wins.headers) CHECK(name.find("Access-Control") == std::string::npos);

    {   // B-5: manual port rules from Settings > Ports. QEMU is a fake HMP; the probe says 8080 is busy.
        const auto profile = root_path / "b5profile";
        fs::create_directories(profile);
        _putenv_s("USERPROFILE", profile.string().c_str());
        std::ofstream(profile / ".wsmacconfig", std::ios::binary) << "# mine\n[network]\nexcludePorts = 5432\n";
        std::vector<std::string> sent;
        bool running = true;
        std::string add_output;
        ctx.hmp = [&](const std::string& line, std::string& out) {
            if (!running) return false;
            sent.push_back(line);
            out = line.rfind("hostfwd_add", 0) == 0 ? add_output : "";
            return true;
        };
        ctx.port_probe = [](const wsm::runtime::PortRule& r) { return r.host_port != 8080; };
        const auto file = [&] {
            std::ifstream in(profile / ".wsmacconfig", std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), {});
        };
        auto add = [&](const std::string& body) { return router.dispatch(req("POST", "/api/settings/ports/add", with(H, json_ct), body)); };
        auto remove = [&](const std::string& body) { return router.dispatch(req("POST", "/api/settings/ports/remove", with(H, json_ct), body)); };
        auto error_of = [](const wsm::http::HttpResponse& r) { return nlohmann::json::parse(r.body).value("error", ""); };
        CHECK(nlohmann::json::parse(router.dispatch(req("GET", "/api/settings/ports", H)).body).at("rules").empty());

        // Guest 22 and LAN rules need confirm; nothing is saved or sent without it.
        auto r = add(R"({"protocol":"tcp","host_port":2222,"guest_port":22})");
        CHECK(r.status == 409 && nlohmann::json::parse(r.body).at("needs_confirm") == true);
        CHECK(add(R"({"protocol":"udp","host_port":5000,"guest_port":5000,"lan":true})").status == 409);
        CHECK(sent.empty() && file().find("[ports]") == std::string::npos);
        // Applied to the running QEMU at once, then saved; the other lines stay.
        r = add(R"({"protocol":"tcp","host_port":2222,"guest_port":22,"confirm":true})");
        CHECK(r.status == 200 && nlohmann::json::parse(r.body).at("applies") == "now");
        CHECK((sent == std::vector<std::string>{"hostfwd_add net0 tcp:127.0.0.1:2222-:22"}));   // nothing to remove first (GL1)
        CHECK(file() == "# mine\n[network]\nexcludePorts = 5432\n[ports]\nrules = tcp:2222:22\n");
        CHECK(add(R"({"protocol":"udp","host_port":5000,"guest_port":5001,"lan":true,"confirm":true})").status == 200);
        CHECK(sent.back() == "hostfwd_add net0 udp:0.0.0.0:5000-:5001");
        CHECK(file().find("rules = tcp:2222:22, udp:5000:5001:lan\n") != std::string::npos);
        const auto listed = nlohmann::json::parse(router.dispatch(req("GET", "/api/settings/ports", H)).body).at("rules");
        CHECK(listed == nlohmann::json::array({{{"protocol", "tcp"}, {"host_port", 2222}, {"guest_port", 22}, {"lan", false}},
                                               {{"protocol", "udp"}, {"host_port", 5000}, {"guest_port", 5001}, {"lan", true}}}));

        // Refusals, each with its message; the file is not touched.
        const std::string before = file();
        sent.clear();
        CHECK(error_of(add(R"({"protocol":"sctp","host_port":9000,"guest_port":90})")) == "The protocol is tcp or udp.");
        CHECK(error_of(add(R"({"protocol":"tcp","host_port":0,"guest_port":90})")) == "Ports are numbers from 1 to 65535.");
        CHECK(error_of(add(R"({"protocol":"tcp","host_port":70000,"guest_port":90})")) == "Ports are numbers from 1 to 65535.");
        CHECK(error_of(add(R"({"protocol":"tcp","host_port":"9000","guest_port":90})")) == "Ports are numbers from 1 to 65535.");
        CHECK(error_of(add(R"({"protocol":"tcp","host_port":9000,"guest_port":90,"lan":"yes"})")) == "lan is true or false.");
        CHECK(error_of(add(R"({"protocol":"tcp","host_port":17521,"guest_port":90})")).find("WSMac's own API port") != std::string::npos);
        CHECK(error_of(add(R"({"protocol":"tcp","host_port":17522,"guest_port":90})")).find("file share port") != std::string::npos);
        const std::string ssh_rule = R"({"protocol":"tcp","guest_port":90,"host_port":)" + std::to_string(wsm::runtime::runtime_ssh_port(root)) + "}";
        CHECK(error_of(add(ssh_rule)).find("SSH port") != std::string::npos);
        CHECK(error_of(add(R"({"protocol":"tcp","host_port":2222,"guest_port":23})")) == "There is already a TCP rule for host port 2222.");
        CHECK(error_of(add(R"({"protocol":"tcp","host_port":3000,"guest_port":3000})")).find("automatically") != std::string::npos);
        auto in_use = add(R"({"protocol":"tcp","host_port":8080,"guest_port":80})");
        CHECK(in_use.status == 400 && error_of(in_use).find("already in use on Windows") != std::string::npos);
        add_output = "Could not set up host forwarding rule 'tcp:127.0.0.1:9000-:90'\r\n";   // QEMU refuses
        auto refused = add(R"({"protocol":"tcp","host_port":9000,"guest_port":90})");
        CHECK(refused.status == 500 && error_of(refused).find("Could not set up host forwarding rule") != std::string::npos);
        add_output.clear();
        CHECK(file() == before);
        CHECK((sent == std::vector<std::string>{"hostfwd_add net0 tcp:127.0.0.1:9000-:90"}));   // only the refused rule reached QEMU

        // macOS not running: saved, applied at the next start.
        running = false;
        r = add(R"({"protocol":"tcp","host_port":9000,"guest_port":90})");
        CHECK(r.status == 200 && nlohmann::json::parse(r.body).at("applies") == "next-start");
        CHECK(file().find("rules = tcp:2222:22, udp:5000:5001:lan, tcp:9000:90\n") != std::string::npos);
        running = true;

        // Remove: out of QEMU and the file; an unknown rule is 404.
        sent.clear();
        CHECK(remove(R"({"protocol":"udp","host_port":5000})").status == 200);
        CHECK((sent == std::vector<std::string>{"hostfwd_remove net0 udp:0.0.0.0:5000"}));
        CHECK(file().find("rules = tcp:2222:22, tcp:9000:90\n") != std::string::npos);
        CHECK(remove(R"({"protocol":"udp","host_port":5000})").status == 404);
        CHECK(remove(R"({"protocol":"tcp"})").status == 400);
        CHECK(remove(R"({"protocol":"tcp","host_port":2222})").status == 200);
        CHECK(remove(R"({"protocol":"tcp","host_port":9000})").status == 200);
        CHECK(file().find("rules = \n") != std::string::npos);
        // GL1: a hand-written rule on the instance's SSH port was never applied by WSMac. Removing it
        // must not take the instance's own SSH forward out of QEMU.
        const int ssh_port = wsm::runtime::runtime_ssh_port(root);
        std::ofstream(profile / ".wsmacconfig", std::ios::binary) << "[ports]\nrules = tcp:" << ssh_port << ":80\n";
        sent.clear();
        CHECK(remove(R"({"protocol":"tcp","host_port":)" + std::to_string(ssh_port) + "}").status == 200);
        CHECK(sent.empty());

        // Not settable through the generic route, and not guest-reachable.
        CHECK(router.dispatch(req("POST", "/api/settings/wsmacconfig", with(H, json_ct), R"({"key":"ports.rules","value":"tcp:1:1"})")).status == 400);
        const Headers guest = {{"host", "10.0.2.2:" + std::to_string(wsm::product::kApiPort)},
                               {"authorization", "Bearer " + token}, {"content-type", "application/json"}};
        CHECK(router.dispatch(req("GET", "/api/settings/ports", guest)).status == 403);
        CHECK(router.dispatch(req("POST", "/api/settings/ports/add", guest, "{}")).status == 403);
        CHECK(router.dispatch(req("POST", "/api/settings/ports/remove", guest, "{}")).status == 403);
        ctx.hmp = nullptr;
        ctx.port_probe = nullptr;
    }
    return 0;
}
