// The desktop (P3) route group (wsmd_routes_desktop.cpp), on real objects on a temp root: the WSMac
// checks P1 A5a moved here from wsmac_wsmd_routes_tests.cpp (Linux values, P3 ruling 1), plus P3 W7's
// lazy display, launch dedupe and no-display answers. The streamer is never started; FakeSink is
// the desktop; fake_reims_ctl stands in for reims-ctl. The /api/apps/import checks went with the
// route (decision 15); the port-rules block is N1's (its routes are built by N1, J5b).
#include "wsm/api_router.hpp"
#include "wsm/app_installer.hpp"
#include "wsm/guest_link.hpp"
#include "wsm/product.hpp"
#include "wsm/runtime_host.hpp"
#include "wsm/storage_move.hpp"
#include "wsm/window_streamer.hpp"
#include "wsm/wsmac_config.hpp"
#include "wsm/wsmd_routes.hpp"
#include "support/fake_sink.hpp"

#include <arpa/inet.h>
#include <poll.h>
#include <signal.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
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

static std::string read_text(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

static Headers with(Headers a, const Headers& b) {
    for (const auto& [k, v] : b) a[k] = v;
    return a;
}

static wsm::runtime::GuestLink idle_link() {   // never started: guest_connected stays false
    return wsm::runtime::GuestLink([] { return std::optional<wsm::runtime::GuestSsh>(); },
                                   [](const wsm::runtime::GuestSsh&) { return 1; });
}

// The pure parts behind the routes: the Display setting and the portal's Response line.
static int pure_checks(const fs::path& root) {
    using wsm::runtime::portal_response_path;
    using wsm::runtime::ui_scale_factor;
    using wsm::runtime::ui_scale_setting;
    CHECK(ui_scale_setting(root.string()) == "auto" && ui_scale_factor("auto") == 1.0f);
    fs::create_directories(root / "runtime" / "config");
    for (const auto& [text, want] : std::vector<std::pair<std::string, std::string>>{
             {"150\n", "150"}, {"300", "300"}, {"130", "auto"}, {"350", "auto"}, {"-25", "auto"}, {"1e3", "auto"}, {"", "auto"}}) {
        std::ofstream(root / "runtime" / "config" / "ui-scale", std::ios::trunc) << text;
        CHECK(ui_scale_setting(root.string()) == want);
    }
    fs::remove(root / "runtime" / "config" / "ui-scale");
    CHECK(ui_scale_factor("150") == 1.5f && ui_scale_factor("100") == 1.0f);

    const std::string h = "/org/freedesktop/portal/desktop/request/1_42/t";
    const std::string resp = h + ": org.freedesktop.portal.Request.Response (uint32 ";
    CHECK(portal_response_path(resp + "0, {'uris': <['file:///home/u/My%20Dir']>, 'choices': <@a(ss) []>})", h) == std::optional<std::string>("/home/u/My Dir"));
    CHECK(portal_response_path(resp + "0, {'uris': <[\"file:///home/u/it's\"]>})", h) == std::optional<std::string>("/home/u/it's"));
    CHECK(portal_response_path(resp + "1, @a{sv} {})", h) == std::optional<std::string>(""));                     // cancelled
    CHECK(portal_response_path(resp + "0, {'uris': <['file://host/x']>})", h) == std::optional<std::string>(""));   // not local
    CHECK(portal_response_path(resp + "0, {'uris': <['file:///a%00b']>})", h) == std::optional<std::string>(""));   // NUL
    CHECK(portal_response_path(resp + "0, {'uris': <['file:///a%0Ab']>})", h) == std::optional<std::string>(""));   // newline
    CHECK(portal_response_path(resp + "0, {'uris': <['file:///a%zz']>})", h) == std::optional<std::string>(""));    // bad escape
    CHECK(portal_response_path(resp + "0, {'uris': <['https://x/y']>})", h) == std::optional<std::string>(""));
    CHECK(!portal_response_path("/org/freedesktop/portal/desktop/request/1_43/t: org.freedesktop.portal.Request.Response (uint32 0, {'uris': <['file:///x']>})", h));
    CHECK(!portal_response_path("Monitoring signals from all objects owned by org.freedesktop.portal.Desktop", h));
    CHECK(!portal_response_path(resp + "0, {'uris': <['file:///x']>})", ""));
    return 0;
}

// A QMP peer on a unix socket, as QEMU's: the greeting, qmp_capabilities and query-status answered, every
// human-monitor-command line recorded. Serves one connection at a time (the client opens one per command).
struct FakeQmp {
    int lis = -1;
    std::thread th;
    std::atomic<bool> stop{false};
    std::mutex m;
    std::vector<std::string> hmp;
    bool start(const std::string& path) {
        std::error_code ec;
        fs::create_directories(fs::path(path).parent_path(), ec);
        ::unlink(path.c_str());
        sockaddr_un a{};
        a.sun_family = AF_UNIX;
        if (path.size() >= sizeof a.sun_path) return false;
        std::memcpy(a.sun_path, path.c_str(), path.size());
        lis = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (lis < 0 || bind(lis, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || listen(lis, 4) != 0) return false;
        th = std::thread([this] {
            while (!stop) {
                pollfd p{lis, POLLIN, 0};
                if (poll(&p, 1, 50) <= 0) continue;
                const int c = accept(lis, nullptr, nullptr);
                if (c < 0) continue;
                timeval tv{2, 0};
                setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
                const std::string greeting = "{\"QMP\": {\"version\": {}, \"capabilities\": []}}\r\n";
                if (write(c, greeting.data(), greeting.size()) < 0) { close(c); continue; }
                std::string buf;
                char ch;
                while (read(c, &ch, 1) == 1) {
                    if (ch != '\n') { buf.push_back(ch); continue; }
                    const auto cmd = json::parse(buf, nullptr, false);
                    buf.clear();
                    std::string reply = "{\"return\": {}}\r\n";
                    const std::string exec = cmd.is_object() ? cmd.value("execute", "") : "";
                    if (exec == "query-status") reply = "{\"return\": {\"status\": \"running\", \"running\": true}}\r\n";
                    if (exec == "human-monitor-command") {
                        std::lock_guard<std::mutex> l(m);
                        hmp.push_back(cmd["arguments"]["command-line"].get<std::string>());
                        reply = "{\"return\": \"\"}\r\n";
                    }
                    if (write(c, reply.data(), reply.size()) < 0) break;
                }
                close(c);
            }
        });
        return true;
    }
    std::vector<std::string> lines() { std::lock_guard<std::mutex> l(m); return hmp; }
    ~FakeQmp() {
        stop = true;
        if (th.joinable()) th.join();
        if (lis >= 0) close(lis);
    }
};

// N1: the port-rules routes (beta.1's checks with Linux values: quince.conf, 17621, 127.0.0.1) and the
// re-apply at each start. QEMU is a fake HMP.
static int port_rule_checks(const fs::path& fake_reims, const fs::path& root_path, wsm::runtime::WsmdContext& ctx, wsm::runtime::RuntimeHost& runtime,
                            wsm::http::ApiRouter& router, const Headers& H, const std::string& token) {
    const std::string root = root_path.string();
    const Headers json_ct = {{"content-type", "application/json"}};
    {   // B-5: manual port rules from Settings > Ports. QEMU is a fake HMP; the probe says 8080 is busy.
        const auto conf = wsm::runtime::wsmac_config_path();
        fs::create_directories(conf.parent_path());
        std::ofstream(conf, std::ios::binary) << "# mine\n[network]\nexcludePorts = 5432\n";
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
        ctx.forwarded_ports = [] { return std::vector<uint16_t>{3000}; };
        const auto file = [&] {
            std::ifstream in(conf, std::ios::binary);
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
        CHECK(error_of(add(R"({"protocol":"tcp","host_port":17621,"guest_port":90})")).find("reserved for Quince's API") != std::string::npos);
        CHECK(error_of(add(R"({"protocol":"tcp","host_port":17622,"guest_port":90})")).find("reserved for Quince's file share") != std::string::npos);
        const std::string ssh_rule = R"({"protocol":"tcp","guest_port":90,"host_port":)" + std::to_string(wsm::runtime::runtime_ssh_port(root)) + "}";
        CHECK(error_of(add(ssh_rule)).find("reserved for macOS's SSH") != std::string::npos);
        CHECK(error_of(add(R"({"protocol":"tcp","host_port":2222,"guest_port":23})")) == "There is already a TCP rule for host port 2222.");
        CHECK(error_of(add(R"({"protocol":"tcp","host_port":3000,"guest_port":3000})")).find("automatically") != std::string::npos);
        auto in_use = add(R"({"protocol":"tcp","host_port":8080,"guest_port":80})");
        CHECK(in_use.status == 400 && error_of(in_use).find("already in use on this computer") != std::string::npos);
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
        std::ofstream(conf, std::ios::binary) << "[ports]\nrules = tcp:" << ssh_port << ":80\n";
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

        // Reserved host ports: the API and share ports, and P1's SSH range, whatever the probe says.
        ctx.port_probe = [](const wsm::runtime::PortRule&) { return true; };
        sent.clear();
        for (const char* p : {"17621", "17622", "54222", "54321"}) {
            auto res = add(std::string(R"({"protocol":"udp","guest_port":90,"host_port":)") + p + "}");
            CHECK(res.status == 400 && error_of(res).find("reserved") != std::string::npos);
        }
        CHECK(sent.empty());

        // A real listener on 127.0.0.1 makes the port busy (the default probe), and nothing is saved or sent.
        ctx.port_probe = nullptr;
        const std::string saved = file();
        {
            const int held = socket(AF_INET, SOCK_STREAM, 0);
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            CHECK(held >= 0 && bind(held, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0);
            socklen_t len = sizeof a;
            getsockname(held, reinterpret_cast<sockaddr*>(&a), &len);
            const std::string body = R"({"protocol":"tcp","guest_port":80,"host_port":)" + std::to_string(ntohs(a.sin_port)) + "}";
            const auto busy = add(body);
            CHECK(busy.status == 400 && error_of(busy).find("in use") != std::string::npos);
            CHECK(sent.empty() && file() == saved);
            close(held);
        }
        ctx.port_probe = [](const wsm::runtime::PortRule&) { return true; };

        // The 65th rule is refused.
        {
            std::string rules;
            for (int i = 0; i < 64; ++i) rules += (i ? ", tcp:" : "tcp:") + std::to_string(20000 + i) + ":80";
            std::ofstream(conf, std::ios::binary) << "[ports]\nrules = " << rules << "\n";
            const auto full = add(R"({"protocol":"tcp","host_port":9000,"guest_port":90})");
            CHECK(full.status == 400 && error_of(full).find("at most 64") != std::string::npos);
        }

        // remove while QMP is unreachable: refused with 503, the rule stays listed and saved, nothing is
        // claimed closed; once QMP answers again the same remove works.
        std::ofstream(conf, std::ios::binary) << "[ports]\nrules = tcp:2222:22\n";
        running = true;
        CHECK(add(R"({"protocol":"tcp","host_port":9100,"guest_port":91})").status == 200);   // applied to this QEMU
        running = false;
        const std::string kept = file();
        const auto stuck = remove(R"({"protocol":"tcp","host_port":9100})");
        CHECK(stuck.status == 503 && error_of(stuck).find("can't reach macOS") != std::string::npos);
        CHECK(file() == kept && file().find("tcp:9100:91") != std::string::npos);
        running = true;
        CHECK(remove(R"({"protocol":"tcp","host_port":9100})").status == 200 && file().find("9100") == std::string::npos);

        // A UDP rule on the instance's SSH port is not refused (the SSH forward is TCP): add and start agree.
        const int ssh = wsm::runtime::runtime_ssh_port(root);
        CHECK(add(R"({"protocol":"udp","guest_port":53,"host_port":)" + std::to_string(ssh) + "}").status == 200);
        CHECK(remove(R"({"protocol":"udp","host_port":)" + std::to_string(ssh) + "}").status == 200);
        ctx.hmp = nullptr;
        ctx.port_probe = nullptr;
        ctx.forwarded_ports = nullptr;
    }

    // A real start re-applies the saved rules. fake reims-ctl starts macOS; a process that is the install's
    // qemu binary then appears (no QMP yet: Starting); when a QMP peer answers, one pass of the loop quinced
    // runs every 5 s (port_rule_pass) puts both saved rules into it. The peer records the hostfwd_add lines.
    {
        const auto conf = wsm::runtime::wsmac_config_path();
        std::ofstream(conf, std::ios::binary) << "[ports]\nrules = tcp:2222:22, udp:5000:5001:lan\n";
        std::string why;
        CHECK(runtime.ensure_running(why));
        const fs::path qemu = wsm::runtime::runtime_qemu_executable(root_path);
        fs::create_directories(qemu.parent_path());
        fs::copy_file(fake_reims, qemu, fs::copy_options::overwrite_existing);
        const pid_t qpid = fork();
        if (qpid == 0) { execl(qemu.c_str(), qemu.c_str(), "sleep", "60000", nullptr); _exit(127); }
        CHECK(qpid > 0);
        std::ofstream(fs::path(runtime.current().vm_dir()) / "qemu.pid") << qpid << "\n";
        for (int i = 0; i < 200 && runtime.pid() != static_cast<uint32_t>(qpid); ++i) std::this_thread::sleep_for(10ms);
        CHECK(runtime.pid() == static_cast<uint32_t>(qpid));
        const wsm::runtime::PortProbe all_free = [](const wsm::runtime::PortRule&) { return true; };
        std::vector<std::string> log;
        wsm::runtime::PortRuleSync sync;
        const auto pass = [&] { return wsm::runtime::port_rule_pass(sync, runtime, root, all_free, [&](const std::string& s) { log.push_back(s); }); };
        FakeQmp qmp;
        CHECK(pass().state == wsm::runtime::RtState::Starting && qmp.lines().empty());   // QMP not answering yet
        CHECK(qmp.start(runtime.qmp_socket()));                                           // the edge: QMP answers
        const auto up = pass();
        CHECK(up.state == wsm::runtime::RtState::Running);
        CHECK((qmp.lines() == std::vector<std::string>{"hostfwd_add net0 tcp:127.0.0.1:2222-:22", "hostfwd_add net0 udp:0.0.0.0:5000-:5001"}));
        pass();
        CHECK(qmp.lines().size() == 2);   // the same QEMU: nothing again
        CHECK((log == std::vector<std::string>{"rule tcp:2222:22 applied", "rule udp:5000:5001:lan applied"}));
        {   // P7: reims's device-loss line in this run's qemu.log is "gpu_lost" until the next start's line.
            const fs::path qlog = fs::path(runtime.current().vm_dir()) / "logs" / "qemu.log";
            fs::create_directories(qlog.parent_path());
            const auto gpu_lost = [&] { return json::parse(router.dispatch(req("GET", "/api/vm/status", H)).body).value("gpu_lost", false); };
            std::ofstream(qlog, std::ios::binary) << "reims-ctl 0.1.0 started sonoma at 2026-12-12 19:28:20 +0100\n";
            CHECK(!gpu_lost());
            std::ofstream(qlog, std::ios::binary | std::ios::app)
                << "reims-vgpu: the rt platform's device on Quadro M2200 (10de:1436) was lost at vkQueueSubmit2 (ERROR_DEVICE_LOST), "
                   "with 44 command buffers committed and not complete: every command buffer fails from here on, and nothing makes "
                   "the device again (rt-device-lost)\n";
            CHECK(gpu_lost());
            CHECK(gpu_lost());   // still lost on the next poll
            std::ofstream(qlog, std::ios::binary | std::ios::app) << "reims-ctl 0.1.0 started sonoma at 2026-12-12 20:00:00 +0100\n";
            CHECK(!gpu_lost());  // macOS restarted
            std::ofstream(qlog, std::ios::binary | std::ios::app) << "nothing makes the device again (rt-device-lost)\n";
            CHECK(gpu_lost());
            {   // reims-ctl rotated the log at a restart nobody polled: a new file, longer than the old one.
                const fs::path fresh = qlog.string() + ".new";
                std::ofstream(fresh, std::ios::binary) << "reims-ctl 0.1.0 started sonoma at 2026-12-12 21:00:00 +0100\n"
                                                       << std::string(4096, 'x') << "\n";
                CHECK(fs::file_size(fresh) > fs::file_size(qlog));
                fs::rename(fresh, qlog);
            }
            CHECK(!gpu_lost());
            kill(qpid, SIGKILL);
            waitpid(qpid, nullptr, 0);
            CHECK(!gpu_lost());  // macOS is off: nothing to restart
        }
        fs::remove(fs::path(runtime.current().vm_dir()) / "qemu.pid");
        // The supervise loop must call it: quinced's wiring is port_rule_pass, not a copy of the tick.
        // WSM_SOURCE_DIR, not __FILE__: -ffile-prefix-map (P8) rewrites __FILE__ to /quince-src.
        std::ifstream wsmd(fs::path(WSM_SOURCE_DIR) / "src" / "wsm-runtime" / "src" / "wsmd.cpp");
        const std::string wsmd_src((std::istreambuf_iterator<char>(wsmd)), {});
        CHECK(wsmd_src.find("wsm::runtime::port_rule_pass(port_rule_sync, runtime, wsm_root,") != std::string::npos);
        // P6 N1b/N2a: the [experimental] flags (off by default) reach the streamer on each display connect.
        CHECK(wsmd_src.find("streamer_p->set_horizontal_scroll(cfg.experimental.horizontal_scroll);") != std::string::npos);
        CHECK(wsmd_src.find("streamer_p->set_text_input(cfg.experimental.text_input);") != std::string::npos);
        CHECK(wsmd_src.find("streamer_p->set_fractional_scale(cfg.experimental.fractional_scale);") != std::string::npos);   // P6 G2
        // Review N1: the watcher skips Quince's typed text whenever key routing may send text (config or live flag).
        std::ifstream ws_file(fs::path(WSM_SOURCE_DIR) / "src" / "wsm-runtime" / "src" / "window_streamer.cpp");
        const std::string ws_src((std::istreambuf_iterator<char>(ws_file)), {});
        CHECK(ws_src.find("window_script(cfg.experimental.quiet_watcher, cfg.experimental.text_input || text_input_.load())") != std::string::npos);
    }
    return 0;
}

static int run(const fs::path& base, const fs::path& fake_reims) {
    const fs::path root_path = base / "root";
    const std::string root = root_path.string();
    const fs::path home = base / "home";
    fs::create_directories(home / wsm::product::kShareName);
    setenv("HOME", home.c_str(), 1);
    setenv("XDG_CONFIG_HOME", (base / "config").c_str(), 1);
    setenv(wsm::product::kRootEnvVar, root.c_str(), 1);
    fs::create_directories(root_path);
    if (const int rc = pure_checks(base / "pure")) return rc;
    const fs::path ui = base / "ui";
    fs::create_directories(ui);
    std::ofstream(ui / "index.html") << "ok";
    const std::string ui_dir = ui.string();
    // An installed, stopped macOS: a launch would start it through the fake reims-ctl.
    const fs::path vm = root_path / "runtime" / "reims-ctl" / "vms" / wsm::product::kVmName;
    fs::create_directories(vm);
    std::ofstream(vm / "vm.toml") << "name = \"" << wsm::product::kVmName << "\"\ncpus = 2\nmemory_mib = 4096\n[network]\nssh_port = 53299\n";
    const fs::path bin = root_path / "cache" / "cargo" / "bin";
    fs::create_directories(bin);
    fs::copy_file(fake_reims, bin / "reims-ctl");
    const fs::path gate = bin / "start-gate", entered = bin / "start-entered";

    wsm::runtime::Provisioner provisioner(root);
    wsm::runtime::RuntimeHost runtime(root);
    wsm::runtime::AppRegistry apps((root_path / "runtime/config/apps.json").string());
    apps.upsert({"com.apple.TextEdit", "TextEdit", "1.0", "", "/System/Applications/TextEdit.app", "", ""});
    std::mutex apps_mu;
    auto link = idle_link();
    wsm::runtime::AppInstaller installer(root, runtime, link, [] { return std::optional<wsm::runtime::GuestSsh>(); }, apps, apps_mu);
    wsm::runtime::WebDavServer share(wsm::core::webdav_port(), std::string(32, 'a'));
    const std::string share_off_file = root + "/runtime/config/share-off";
    std::atomic<int64_t> cli_keepalive_ms{0};
    wsm::runtime::JobRunner jobs;
    wsm::desktop::FakeSink sink;
    wsm::runtime::WindowStreamer streamer(sink, root, [] { return std::optional<wsm::runtime::GuestSsh>(); }, link);
    wsm::runtime::WsmdContext ctx{root, ui_dir, provisioner, runtime, share, link, share_off_file, cli_keepalive_ms, jobs,
                                  apps, apps_mu, installer};
    int ui_scale_applied = 0;
    std::vector<bool> clipboard_set, associations_set;
    wsm::desktop::WindowSink* desktop = nullptr;   // no graphical session until set
    ctx.streamer = &streamer;
    ctx.desktop = [&] { return desktop; };
    ctx.display_connected = [&] { return desktop != nullptr; };
    ctx.open_windows = [&] { return streamer.window_count(); };
    ctx.apply_ui_scale = [&] { ++ui_scale_applied; };
    ctx.clipboard_changed = [&](bool on) { clipboard_set.push_back(on); };
    ctx.file_associations = [&](bool on) { associations_set.push_back(on); return true; };

    const std::string token(64, 'f');
    const std::string host = "127.0.0.1:" + std::to_string(wsm::product::kApiPort);
    wsm::http::ApiRouter router(token, wsm::core::api_port());
    wsm::runtime::register_wsmd_routes(router, ctx);
    wsm::runtime::register_desktop_routes(router, ctx);
    router.set_guest_detector([](const HttpRequest& q) { return q.header("host").rfind("10.0.2.2:", 0) == 0; });
    const Headers H = {{"host", host}, {"authorization", "Bearer " + token}};
    const Headers json_ct = {{"content-type", "application/json"}};
    const Headers text_ct = {{"content-type", "text/plain"}};
    const auto wait_job = [&](uint64_t id) {
        json t;
        for (int i = 0; i < 300; ++i) {
            t = json::parse(router.dispatch(req("GET", "/api/jobs?id=" + std::to_string(id), H)).body);
            if (t.at("state") != "running") break;
            std::this_thread::sleep_for(50ms);
        }
        return t;
    };

    {   // Every desktop route: the token, and never the guest (H5).
        const std::vector<std::pair<const char*, const char*>> routes = {
            {"POST", "/api/apps/launch"}, {"POST", "/api/apps/check"}, {"POST", "/api/apps/force-quit"},
            {"GET", "/api/apps/quit-unconfirmed"}, {"GET", "/api/stream/status"}, {"GET", "/api/stream/latency"},
            {"GET", "/api/stream/windows"}, {"POST", "/api/stream/key"}, {"POST", "/api/stream/dump"}, {"GET", "/api/windows"},
            {"GET", "/api/settings/clipboard"}, {"POST", "/api/settings/clipboard"}, {"GET", "/api/settings/ui-scale"},
            {"POST", "/api/settings/ui-scale"},
            {"GET", "/api/settings/file-associations"}, {"POST", "/api/settings/file-associations"},
            {"POST", "/api/fs/open"}, {"POST", "/api/dialog/pick-app"},
            {"GET", "/api/settings/ports"}, {"POST", "/api/settings/ports/add"}, {"POST", "/api/settings/ports/remove"},
            {"GET", "/api/usb/devices"}, {"POST", "/api/usb/attach"}, {"POST", "/api/usb/detach"}};
        const Headers guest = {{"host", "10.0.2.2:" + std::to_string(wsm::product::kApiPort)},
                               {"authorization", "Bearer " + token}, {"content-type", "application/json"}};
        for (const auto& [m, p] : routes) {
            const std::string body = std::string(m) == "POST" ? "{}" : "";
            CHECK(router.dispatch(req(m, p, {{"host", host}, {"content-type", "application/json"}}, body)).status == 401);
            CHECK(router.dispatch(req(m, p, guest, body)).status == 403);
        }
    }
    // decision 15: host-side .app registration is gone; a .app goes through /api/apps/install.
    CHECK(router.dispatch(req("POST", "/api/apps/import", with(H, json_ct), R"({"path":"/x/A.app"})")).status == 404);

    // The moved WSMac checks.
    CHECK(router.dispatch(req("POST", "/api/settings/ui-scale", with(H, text_ct), "150")).status == 415);            // old text body
    CHECK(router.dispatch(req("POST", "/api/settings/ui-scale", with(H, json_ct), R"({"setting":"huge"})")).status == 400);
    CHECK(router.dispatch(req("POST", "/api/settings/ui-scale", with(H, json_ct), R"({"setting":130})")).status == 400);
    CHECK(ui_scale_applied == 0);
    CHECK(router.dispatch(req("POST", "/api/settings/ui-scale", with(H, json_ct), R"({"setting":150})")).status == 200);
    CHECK(ui_scale_applied == 1);
    {
        const auto s = json::parse(router.dispatch(req("GET", "/api/settings/ui-scale", H)).body);
        CHECK(s.at("setting") == "150" && s.at("scale") == 150);
        CHECK(router.dispatch(req("POST", "/api/settings/ui-scale", with(H, json_ct), R"({"setting":"auto"})")).status == 200);
        CHECK(json::parse(router.dispatch(req("GET", "/api/settings/ui-scale", H)).body).at("scale") == 100);
    }
    CHECK(router.dispatch(req("POST", "/api/settings/auto-start", with(H, json_ct), R"({"enabled":"yes"})")).status == 400);
    CHECK(router.dispatch(req("POST", "/api/settings/auto-start", with(H, json_ct), R"({})")).status == 400);
    CHECK(router.dispatch(req("GET", "/api/apps/icon?id=%zz", H)).status == 400);                               // TD-02 regression
    CHECK(router.dispatch(req("GET", "/ui/..%2Findex.html", {{"host", host}})).status == 404);
    CHECK(router.dispatch(req("GET", "/ui/..%2F..%2F..%2Fsecret.txt", {{"host", host}})).status == 404);
    CHECK(router.dispatch(req("GET", "/ui/%2Fetc%2Fpasswd", {{"host", host}})).status == 404);                  // TD-47, Linux form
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
    // E6 (TD-35): the clipboard toggle, kept as runtime/config/clipboard-off; quinced hears each change.
    const auto clip_off = root_path / "runtime" / "config" / "clipboard-off";
    CHECK(json::parse(router.dispatch(req("GET", "/api/settings/clipboard", H)).body).at("enabled") == true);
    CHECK(router.dispatch(req("POST", "/api/settings/clipboard", with(H, json_ct), R"({"enabled":false})")).status == 200);
    CHECK(fs::exists(clip_off));
    CHECK(json::parse(router.dispatch(req("GET", "/api/settings/clipboard", H)).body).at("enabled") == false);
    CHECK(router.dispatch(req("POST", "/api/settings/clipboard", with(H, json_ct), R"({"enabled":true})")).status == 200);
    CHECK(!fs::exists(clip_off));
    CHECK(router.dispatch(req("POST", "/api/settings/clipboard", with(H, json_ct), R"({"enabled":"no"})")).status == 400);
    CHECK((clipboard_set == std::vector<bool>{false, true}));
    {   // D2: USB passthrough through reims-ctl usb, on a fake sysfs (an iPhone on 3-2, a hub, a keyboard).
        const fs::path sys = base / "sys", usb = sys / "bus" / "usb" / "devices";
        const auto put = [](const fs::path& dir, const std::map<std::string, std::string>& files) {
            fs::create_directories(dir);
            for (const auto& [k, v] : files) std::ofstream(dir / k) << v << "\n";
        };
        const auto dev = [&](const std::string& name, const std::string& vid, const std::string& pid, const std::string& cls, const std::string& ifc) {
            put(usb / name, {{"idVendor", vid}, {"idProduct", pid}, {"bDeviceClass", cls}, {"bDeviceSubClass", "00"},
                             {"bDeviceProtocol", "00"}, {"busnum", "3"}, {"devnum", "5"}});
            put(usb / (name + ":1.0"), {{"bInterfaceClass", ifc.substr(0, 2)}, {"bInterfaceSubClass", ifc.substr(3, 2)}, {"bInterfaceProtocol", ifc.substr(6, 2)}});
        };
        dev("3-2", "05ac", "12a8", "00", "06/01/01");
        dev("3-3", "05e3", "0610", "09", "09/00/00");
        dev("3-4", "046d", "c31c", "00", "03/01/01");
        fs::create_directories(sys / "class" / "net");
        fs::create_directories(sys / "class" / "input");
        fs::create_directories(sys / "class" / "block");
        ctx.usb_sysfs = sys.string();
        const fs::path calls = bin / "calls.log", listing = bin / "usb-list", said = bin / "usb-said", fails = bin / "usb-fails";
        const std::string vm = wsm::product::kVmName;
        const auto clear = [&] { std::ofstream(calls, std::ios::trunc).close(); };
        const auto log = [&] { return read_text(calls); };
        const auto devices = [&] { return json::parse(router.dispatch(req("GET", "/api/usb/devices", H)).body).at("devices"); };
        clear();
        auto list = router.dispatch(req("GET", "/api/usb/devices", H));
        CHECK(list.status == 200);
        CHECK(devices().size() == 3);                                            // U-1: hub and keyboard listed as refused, after the offered ones
        CHECK(devices()[0] == json({{"id", "3-p2-4776"}, {"kind", "apple"}, {"vendor", 0x05ac}, {"product", 0x12a8}, {"attached", false},
                                    {"offered", true}, {"bus", 3}, {"address", 5}, {"port", "2"}}));
        CHECK(devices()[1] == json({{"id", "3-p3-1552"}, {"kind", ""}, {"vendor", 0x05e3}, {"product", 0x0610}, {"attached", false},
                                    {"offered", false}, {"refused", "it is a USB hub"}, {"bus", 3}, {"address", 5}, {"port", "3"}}));
        CHECK(devices()[2].at("refused") == "it is a keyboard, mouse or other input device");
        CHECK(log().rfind("usb " + vm + "\n", 0) == 0);                          // attached comes from reims-ctl usb <vm>
        const auto post = [&](const char* p, const std::string& body) { return router.dispatch(req("POST", p, with(H, json_ct), body)); };
        const auto error_of = [](const wsm::http::HttpResponse& r) { return json::parse(r.body).value("error", ""); };
        clear();
        {   // U-1: a refused device stays refused, with its reason, both ways
            auto r = post("/api/usb/attach", R"({"id":"3-p4-49948"})");
            CHECK(r.status == 409 && error_of(r) == "Quince doesn't offer this device: it is a keyboard, mouse or other input device.");
            CHECK(post("/api/usb/detach", R"({"id":"3-p3-1552"})").status == 409);
        }
        CHECK(post("/api/usb/attach", R"({"id":"3-p9-1"})").status == 404);
        CHECK(post("/api/usb/attach", R"({"id":7})").status == 400);
        CHECK(post("/api/usb/detach", R"({})").status == 400);
        CHECK(log().find("--add") == std::string::npos);                          // nothing reached reims-ctl
        {   // not during setup (beta.1)
            const auto setup = runtime.current().setup_running();
            fs::create_directories(setup.parent_path());
            std::ofstream(setup) << "1";
            CHECK(post("/api/usb/attach", R"({"id":"3-p2-4776"})").status == 409);
            fs::remove(setup);
        }
        {   // final review I1: nor during a storage move (reims-ctl usb writes vm.toml)
            const auto journal = wsm::runtime::move_journal_path(root_path);
            fs::create_directories(journal.parent_path());
            std::ofstream(journal) << R"({"state":"copying","to":"/x/Quince-Runtime","src":[]})";
            for (const char* p : {"/api/usb/attach", "/api/usb/detach"}) {
                const auto blocked = post(p, R"({"id":"3-p2-4776"})");
                CHECK(blocked.status == 409 && error_of(blocked) == wsm::runtime::kMoveUnfinished);
            }
            CHECK(log().find("--add") == std::string::npos && log().find("--remove") == std::string::npos);
            fs::remove(journal);
        }
        auto r = post("/api/usb/attach", R"({"id":"3-p2-4776"})");
        CHECK(r.status == 200 && json::parse(r.body) == json({{"ok", true}, {"applies", "next-start"}}));   // macOS not running
        CHECK(log().find("usb " + vm + " --add 3-2\n") != std::string::npos && log().find("--remove") == std::string::npos);
        std::ofstream(listing) << " 1. [x] Apple iPhone  [05ac:12a8]\nGive it one with: reims-ctl usb NAME --add NUMBER\n";
        CHECK(devices()[0].at("attached") == true);
        clear();
        CHECK(post("/api/usb/detach", R"({"id":"3-p2-4776"})").status == 200);
        CHECK(log().find("usb " + vm + " --remove 3-2\n") != std::string::npos);
        fs::remove(listing);

        // I1: a failed attach takes the saved choice back: this user can't open the device (L-338),
        // QMP failed now (I2: never "applies now"), or reims-ctl failed.
        for (const std::string& says : {std::string("quince-default: Apple iPhone can't be the guest's: you can't open /dev/bus/usb/003/005: add yourself to kvm\n"),
                                        std::string("quince-default: Apple iPhone is the guest's from its next start; attaching it now failed: device busy\n"),
                                        std::string()}) {
            if (says.empty()) std::ofstream(fails) << "1"; else std::ofstream(said, std::ios::trunc) << says;
            clear();
            r = post("/api/usb/attach", R"({"id":"3-p2-4776"})");
            CHECK(r.status == 409 && error_of(r).rfind("macOS can't use the device: ", 0) == 0);
            CHECK(says.empty() || error_of(r).find(says.find("open") != std::string::npos ? "can't open /dev/bus/usb/003/005" : "device busy") != std::string::npos);
            const auto add = log().find("usb " + vm + " --add 3-2\n"), back = log().find("usb " + vm + " --remove 3-2\n");
            CHECK(add != std::string::npos && back != std::string::npos && back > add);
            fs::remove(said);
            fs::remove(fails);
        }
        // I2: a detach QEMU refused stays with macOS until it stops: not a 200.
        std::ofstream(listing) << " 1. [x] Apple iPhone  [05ac:12a8]\n";
        std::ofstream(said) << "quince-default: Apple iPhone stays the guest's until the VM stops: device in use\n";
        r = post("/api/usb/detach", R"({"id":"3-p2-4776"})");
        CHECK(r.status == 409 && error_of(r) == "Quince couldn't disconnect the device: it stays with macOS until macOS stops: device in use");
        fs::remove(said);

        // I1: every saved choice is listed and can be disconnected, also one Quince no longer
        // offers (the keyboard) or that is not plugged in; neither can be attached.
        std::ofstream(listing, std::ios::trunc) << " 1. [x] Apple iPhone  [05ac:12a8]\n 2. [x] Keyboard  [046d:c31c]  keyboard\n"
                                                   " 3. [x] Gone  [1a86:7523]  not plugged in at 3-9\nGive it one with: reims-ctl usb NAME --add NUMBER\n";
        clear();
        auto rows = devices();
        CHECK(rows.size() == 4 && rows[0].at("id") == "3-p2-4776" && rows[0].at("attached") == true);
        CHECK(rows[3].at("id") == "3-p3-1552");   // the hub, refused; the chosen keyboard is only rows[1] (size 4, not 5)
        CHECK(log().find("usb " + vm + " --remove 3-4\n") != std::string::npos);   // review I2: the GET took the keyboard's choice back
        CHECK(rows[1] == json({{"id", "chosen-046d:c31c"}, {"kind", ""}, {"vendor", 0x046d}, {"product", 0xc31c}, {"attached", true},
                               {"offered", false}, {"reason", "it is a keyboard, mouse or other input device"}}));
        CHECK(rows[2].at("id") == "chosen-1a86:7523-3-9" && rows[2].at("reason") == "not plugged in");
        CHECK(post("/api/usb/attach", R"({"id":"chosen-046d:c31c"})").status == 404);
        clear();
        CHECK(post("/api/usb/detach", R"({"id":"chosen-046d:c31c"})").status == 200);
        CHECK(post("/api/usb/detach", R"({"id":"chosen-1a86:7523-3-9"})").status == 200);
        CHECK(log().find("usb " + vm + " --remove 2\n") != std::string::npos);      // reims-ctl's row number (review N1)
        CHECK(log().find("usb " + vm + " --remove 3\n") != std::string::npos);
        // N1: an unplugged choice is forgotten by reims-ctl's row number while its twin (same ids) is plugged in.
        std::ofstream(listing, std::ios::trunc) << " 1. [ ] Apple iPhone  [05ac:12a8]\n 2. [x] Apple iPhone  [05ac:12a8]  not plugged in at 3-9\n"
                                                   "Give it one with: reims-ctl usb NAME --add NUMBER\n";
        rows = devices();
        CHECK(rows.size() == 4 && rows[0].at("id") == "3-p2-4776" && rows[0].at("attached") == false);
        CHECK(rows[1].at("id") == "chosen-05ac:12a8-3-9" && rows[1].at("reason") == "not plugged in");
        clear();
        CHECK(post("/api/usb/detach", R"({"id":"chosen-05ac:12a8-3-9"})").status == 200);
        CHECK(log().find("usb " + vm + " --remove 2\n") != std::string::npos && log().find("--remove 05ac:12a8") == std::string::npos);
        // N3: a rollback reims-ctl refused says the choice is still saved.
        fs::remove(listing);
        std::ofstream(fails) << "1";
        std::ofstream(bin / "usb-remove-fails") << "1";
        r = post("/api/usb/attach", R"({"id":"3-p2-4776"})");
        CHECK(r.status == 409 && error_of(r).find("it is still saved; disconnect it in the list.") != std::string::npos);
        fs::remove(fails);
        fs::remove(bin / "usb-remove-fails");
        // N2: an input device whose real path can't be resolved: the host's input is not fully known,
        // so nothing is offered, and a saved choice says why.
        fs::create_directory_symlink(sys / "missing-input", sys / "class" / "input" / "input3");
        std::ofstream(listing, std::ios::trunc) << " 1. [x] Apple iPhone  [05ac:12a8]\n";
        rows = devices();
        CHECK(rows.size() == 1 && rows[0].at("offered") == false &&
              rows[0].at("reason") == "Quince couldn't read all of this computer's USB and input devices, so it offers none");
        CHECK(post("/api/usb/attach", R"({"id":"3-p2-4776"})").status == 404);
        fs::remove(sys / "class" / "input" / "input3");
        {   // Review I2: a start takes back a saved choice the rules refuse now (the keyboard, row 2), then starts.
            std::ofstream(listing, std::ios::trunc) << " 1. [x] Apple iPhone  [05ac:12a8]\n 2. [x] Keyboard  [046d:c31c]  keyboard\n";
            runtime.usb_sysfs = sys.string();
            clear();
            std::string why;
            CHECK(runtime.ensure_running(why));
            CHECK(log().find("usb " + vm + " --remove 3-4\n") != std::string::npos && log().find("--remove 3-2") == std::string::npos);
            CHECK(read_text(root_path / "logs" / "runtime.log").find("USB: took back the saved choice 046d:c31c: it is a keyboard") != std::string::npos);
            std::ofstream(bin / "usb-remove-fails") << "1";
            CHECK(!runtime.ensure_running(why) && why.find("couldn't take back the saved USB choice 046d:c31c") != std::string::npos);
            fs::remove(bin / "usb-remove-fails");
            // Review N3: fail closed. A saved choice with the host's USB devices unread: no start.
            runtime.usb_sysfs = (base / "nosys").string();
            CHECK(!runtime.ensure_running(why) && why.find("couldn't read this computer's USB devices") != std::string::npos);
            runtime.usb_sysfs = sys.string();
            // reims-ctl's list unreadable: refused only when vm.toml holds a saved choice.
            std::ofstream(listing, std::ios::trunc) << "{\"devices\": []}\n";
            CHECK(runtime.ensure_running(why));
            const fs::path toml = fs::path(runtime.vm_dir()) / "vm.toml";
            const std::string kept = read_text(toml);
            std::ofstream(toml, std::ios::app) << "\n[[usb]]\nvendor_id = 0x046d\nproduct_id = 0xc31c\n";
            CHECK(!runtime.ensure_running(why) && why.find("couldn't check the saved USB devices") != std::string::npos);
            std::ofstream(toml, std::ios::trunc) << kept;
            runtime.usb_sysfs = "/sys";
        }
        // M2: a listing reims-ctl changed the format of is an error, not "nothing chosen".
        std::ofstream(listing, std::ios::trunc) << "{\"devices\": []}\n";
        CHECK(router.dispatch(req("GET", "/api/usb/devices", H)).status == 502);
        fs::remove(listing);
        fs::remove(calls);
        ctx.usb_sysfs = (base / "nosys").string();
        CHECK(devices() == json::array());
    }
    auto wins = router.dispatch(req("GET", "/api/windows", H));
    CHECK(wins.status == 200 && json::parse(wins.body).is_array());                                  // valid JSON array
    for (const auto& [name, value] : wins.headers) CHECK(name.find("Access-Control") == std::string::npos);

    {   // L1/L3: Open .dmg and .pkg files with Quince (the beta.1 marker, applied through the hook).
        const auto marker = root_path / "runtime" / "config" / "file-associations";
        CHECK(json::parse(router.dispatch(req("GET", "/api/settings/file-associations", H)).body).at("enabled") == false);
        CHECK(router.dispatch(req("POST", "/api/settings/file-associations", with(H, json_ct), R"({"enabled":true})")).status == 200);
        CHECK(fs::exists(marker) && json::parse(router.dispatch(req("GET", "/api/settings/file-associations", H)).body).at("enabled") == true);
        CHECK(router.dispatch(req("POST", "/api/settings/file-associations", with(H, json_ct), R"({"enabled":1})")).status == 400);
        ctx.file_associations = [&](bool on) { associations_set.push_back(on); return false; };   // xdg-mime failed
        CHECK(router.dispatch(req("POST", "/api/settings/file-associations", with(H, json_ct), R"({"enabled":false})")).status == 500);
        CHECK(fs::exists(marker));                                                                        // left as it was
        ctx.file_associations = nullptr;
        CHECK(router.dispatch(req("POST", "/api/settings/file-associations", with(H, json_ct), R"({"enabled":false})")).status == 200);
        CHECK(!fs::exists(marker) && (associations_set == std::vector<bool>{true, false}));
    }

    {   // status_graphics_mode: [runtime] graphics = vmware-svga (CLI-only mode, J11) and the display fields.
        const auto conf = wsm::runtime::wsmac_config_path();
        fs::create_directories(conf.parent_path());
        std::ofstream(conf, std::ios::trunc) << "[runtime]\ngraphics = vmware-svga\n";
        const auto st = json::parse(router.dispatch(req("GET", "/api/vm/status", H)).body);
        fs::remove(conf);
        CHECK(st.at("graphics") == "vmware-svga");
        CHECK(st.at("display") == false && st.at("open_windows") == 0);
    }

    // launch_no_display_503: no graphical session; answered before macOS is started.
    std::ofstream(gate) << "hold";
    {
        const auto r = router.dispatch(req("POST", "/api/apps/launch", with(H, json_ct), R"({"id":"com.apple.TextEdit"})"));
        CHECK(r.status == 503 && json::parse(r.body) == json({{"ok", false}, {"error", "no graphical session"}}));
        CHECK(router.dispatch(req("POST", "/api/fs/open", with(H, json_ct), "{}")).status == 503);
        std::this_thread::sleep_for(200ms);
        CHECK(!fs::exists(entered) && !jobs.any_running());   // reims-ctl start never ran
        CHECK(router.dispatch(req("POST", "/api/apps/launch", with(H, json_ct), R"({"id":"com.apple.TextEdit","files":"/x"})")).status == 400);
        const std::string many = R"({"id":"com.apple.TextEdit","files":[)" + [] {
            std::string s;
            for (int i = 0; i < 33; ++i) s += std::string(i ? "," : "") + "\"/x" + std::to_string(i) + "\"";
            return s;
        }() + "]}";
        CHECK(router.dispatch(req("POST", "/api/apps/launch", with(H, json_ct), many)).status == 400);     // over 32 files
    }

    desktop = &sink;
    CHECK(json::parse(router.dispatch(req("GET", "/api/vm/status", H)).body).at("display") == true);
    {   // Single instance: a second launch with no files joins the running job; one with files is its own job.
        const auto launch = [&](const std::string& body) {
            const auto r = router.dispatch(req("POST", "/api/apps/launch", with(H, json_ct), body));
            return r.status == 202 ? json::parse(r.body).at("job").get<uint64_t>() : 0;
        };
        const uint64_t first = launch(R"({"id":"com.apple.TextEdit"})");
        CHECK(first != 0);
        for (int i = 0; i < 200 && !fs::exists(entered); ++i) std::this_thread::sleep_for(10ms);
        CHECK(fs::exists(entered));                                          // held in reims-ctl start
        CHECK(launch(R"({"id":"com.apple.TextEdit"})") == first);
        const uint64_t with_file = launch(R"({"id":"com.apple.TextEdit","files":["/nonexistent/a.txt"]})");
        CHECK(with_file != 0 && with_file != first);
        fs::remove(gate);
        CHECK(wait_job(first).at("state") == "done" && wait_job(with_file).at("state") == "done");
    }
    {   // W7 review I1 (spec 9): macOS up, a display available, no launch: no Wayland connect, and
        // idle still pauses (L-205). A launch then connects; so does the Manager asking for windows.
        int connects = 0;
        wsm::desktop::LazyDesktop lazy([&](wsm::desktop::HostEvents) -> std::unique_ptr<wsm::desktop::WindowSink> {
            ++connects;
            return std::make_unique<wsm::desktop::FakeSink>();
        }, {});
        ctx.desktop = [&] { return lazy.connect(); };
        ctx.display_connected = [&] { return lazy.connected(); };
        wsm::runtime::GuestLink up([] { return std::optional<wsm::runtime::GuestSsh>(wsm::runtime::GuestSsh{}); },
                                   [](const wsm::runtime::GuestSsh&) { return 0; }, 10ms);
        up.start();
        for (int i = 0; i < 300 && !up.connected(); ++i) std::this_thread::sleep_for(10ms);
        CHECK(up.connected());                                                     // macOS is up
        for (const char* p : {"/api/vm/status", "/api/stream/status", "/api/stream/windows", "/api/apps/quit-unconfirmed",
                              "/api/settings/clipboard", "/api/settings/ui-scale"})
            CHECK(router.dispatch(req("GET", p, H)).status == 200);              // what the CLI and status polls touch
        CHECK(connects == 0 && !lazy.connected());
        CHECK(json::parse(router.dispatch(req("GET", "/api/vm/status", H)).body).at("display") == false);
        CHECK(streamer.window_count() == 0 &&
              wsm::runtime::runtime_idle_ready(true, up.connected(), streamer.window_count(), false, 180001, INT64_MAX));
        const auto r = router.dispatch(req("POST", "/api/apps/launch", with(H, json_ct), R"({"id":"com.apple.TextEdit"})"));
        CHECK(r.status == 202 && connects == 1 && lazy.connected());             // first need: the launch
        CHECK(wait_job(json::parse(r.body).at("job").get<uint64_t>()).at("state") == "done");
        lazy.disconnect();
        CHECK(router.dispatch(req("GET", "/api/windows", H)).status == 200 && connects == 2);   // the Manager's window list
        up.stop();
        ctx.desktop = [&] { return desktop; };
        ctx.display_connected = [&] { return desktop != nullptr; };
    }
    {   // The activation token: "a b" is dropped (the streamer sees ""), a valid one reaches the window.
        streamer.handle_watch_line("S 1440 900");
        streamer.handle_watch_line("W 7|42|0|10|20|640|480|TextEdit|com.apple.TextEdit");
        const auto launch_with = [&](const std::string& tok) {
            const auto r = router.dispatch(req("POST", "/api/apps/launch", with(H, json_ct),
                                               json({{"id", "com.apple.TextEdit"}, {"activation_token", tok}}).dump()));
            return r.status == 202 && wait_job(json::parse(r.body).at("job").get<uint64_t>()).at("state") == "done";
        };
        const auto activations = [&] {
            std::vector<std::string> out;
            for (const auto& c : sink.calls()) if (c.rfind("activate ", 0) == 0) out.push_back(c);
            return out;
        };
        CHECK(launch_with("a b") && activations().empty());
        CHECK(launch_with(std::string(257, 'a')) && activations().empty());   // over 256
        CHECK(launch_with("x11:tok_1.ok-2"));
        CHECK((activations() == std::vector<std::string>{"activate " + std::to_string(wsm::runtime::WindowStreamer::kIdBase | 7) + " x11:tok_1.ok-2"}));
    }
    {   // TD-20: guest strings are escaped in /api/windows and /api/stream/windows.
        streamer.handle_watch_line("W 7|42|0|10|20|640|480|TextEdit|com.apple.TextEdit;9|43|0|30|40|320|200|x\"y|com.x.y");
        const auto w = json::parse(router.dispatch(req("GET", "/api/windows", H)).body, nullptr, false);
        CHECK(w.is_array() && w.size() == 2);
        CHECK(w.is_array() && std::any_of(w.begin(), w.end(), [](const json& e) { return e.value("owner", "") == "x\"y"; }));
        const auto sw = json::parse(router.dispatch(req("GET", "/api/stream/windows", H)).body, nullptr, false);
        CHECK(sw.is_array() && sw.size() == 2);
        CHECK(json::parse(router.dispatch(req("GET", "/api/vm/status", H)).body).at("open_windows") == 2);
    }
    if (const int rc = port_rule_checks(fake_reims, root_path, ctx, runtime, router, H, token)) return rc;
    streamer.stop();
    return 0;
}

int main(int argc, char** argv) {
    if (argc < 2) { std::cerr << "usage: wsmac_wsmd_routes_desktop_tests <fake_reims_ctl>\n"; return 2; }
    const auto base = fs::temp_directory_path() / ("wsmac-routes-desktop-tests-" + std::to_string(getpid()));
    std::error_code ec;
    fs::remove_all(base, ec);
    const int rc = run(base, argv[1]);
    fs::remove_all(base, ec);
    if (rc == 0) std::cout << "wsmac_wsmd_routes_desktop_tests passed\n";
    return rc;
}
