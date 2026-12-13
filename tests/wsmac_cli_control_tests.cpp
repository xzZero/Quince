// quince control verbs (P2 A2) against a real ApiRouter and HttpServer on an ephemeral port:
// --status, --shutdown, --terminate, --version, --path, auth errors and unimplemented verbs.
#include "wsmac/cli.hpp"

#include "wsm/api_listener.hpp"

#include "wsm/api_router.hpp"
#include "wsm/http_server.hpp"
#include "wsm/vm_paths.hpp"

#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <thread>
#include <sstream>
#include <string>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

using wsm::http::HttpRequest;
using wsm::http::json_response;
using Args = std::vector<std::string>;

namespace {

struct Out { int rc; std::string out, err; };

// L-308: counts flushes, so a test sees that each progress line leaves the stream at once
// (a redirected std::cout is block-buffered).
struct FlushCount : std::stringbuf {
    int syncs = 0;
    int sync() override { ++syncs; return std::stringbuf::sync(); }
};

Out ctl(const Args& args, const std::string& token, uint16_t port) {
    const auto parsed = wsmac::parse_args(args);
    std::ostringstream out, err;
    const std::vector<wsm::runtime::Share> shares = {{"Quince-share", "/home/u/Quince-share", wsm::runtime::DriveAccess::ReadWrite},
                                                     {"data", "/mnt/data", wsm::runtime::DriveAccess::ReadOnly}};
    const int rc = wsmac::run_control(parsed.opt, token, port, out, err, shares);
    return {rc, out.str(), err.str()};
}

bool has(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

uint16_t free_port() {
    wsm::http::ApiRouter probe("x", 0);
    wsm::http::HttpServer s(probe);
    std::string err;
    if (!s.listen(0, err)) return 0;
    const uint16_t p = s.port();
    s.stop();
    return p;
}

} // namespace

static int run() {
    {   // This test process serves the API, so api::request may send it the token (P1 per-connection check).
        wsm::core::trusted_api_server() = std::filesystem::read_symlink("/proc/self/exe");
    }
    const std::string tok(64, 'a');
    const uint16_t port = free_port();
    CHECK(port != 0);

    std::mutex mu;
    std::vector<std::string> calls;
    std::atomic<bool> stop_ok{true};
    std::atomic<bool> guest_up{true};
    std::atomic<bool> paused{false};
    std::atomic<bool> gpu_lost{false};
    auto record = [&](const HttpRequest& r) { std::lock_guard<std::mutex> l(mu); calls.push_back(r.method + " " + r.path); };
    wsm::http::ApiRouter router(tok, port);
    router.add({"GET", "/api/vm/status", [&](const HttpRequest& r, const nlohmann::json&) {
        record(r);
        return json_response(200, {{"state", paused ? "paused" : guest_up ? "running" : "waiting_for_guest"}, {"ssh_port", 53223}, {"instance", "sequoia-t"}, {"guest_connected", guest_up.load()},
                                   {"gpu_lost", gpu_lost.load()}});
    }});
    // L-228: start on a paused (crashed) runtime is what makes wsmacd restart it.
    std::atomic<bool> start_fails{false};   // set: the start job (id 8) fails and nothing boots
    router.add({"POST", "/api/vm/start", [&](const HttpRequest& r, const nlohmann::json&) {
        record(r);
        if (!start_fails) { paused = false; guest_up = true; }
        return json_response(202, {{"job", 8}});
    }});
    router.add({"GET", "/api/health", [&](const HttpRequest& r, const nlohmann::json&) {
        record(r);
        return json_response(200, {{"status", "ok"}, {"version", "9.8.7"}});
    }});
    // P1 C3: /api/vm/stop answers 202 with a job; the result comes from GET /api/jobs.
    router.add({"POST", "/api/vm/stop", [&](const HttpRequest& r, const nlohmann::json&) {
        record(r);
        return json_response(202, {{"job", 7}});
    }});
    nlohmann::json job_result;   // set: what the next jobs answer (L-321's storage move)
    std::vector<std::string> job_stages;   // set: running polls with these stages come first, one each
    router.add({"POST", "/api/settings/storage/move", [&](const HttpRequest& r, const nlohmann::json&) {
        record(r);
        return json_response(202, {{"job", 7}});
    }});
    // Auto-update: the check answers update_status; the install is job 9, answering update_job (null: lost, 404).
    nlohmann::json update_status, update_job;
    router.add({"POST", "/api/update/check", [&](const HttpRequest& r, const nlohmann::json&) {
        record(r);
        std::lock_guard<std::mutex> l(mu);
        return json_response(200, update_status);
    }});
    std::atomic<bool> update_busy{false};
    router.add({"POST", "/api/update/install", [&](const HttpRequest& r, const nlohmann::json&) {
        record(r);
        if (update_busy) return json_response(409, {{"ok", false}, {"error", "An update is already running."}});
        return json_response(202, {{"ok", true}, {"job", 9}});
    }});
    router.add({"GET", "/api/jobs", [&](const HttpRequest& r, const nlohmann::json&) {
        std::lock_guard<std::mutex> l(mu);
        if (r.query == "id=9")
            return update_job.is_null() ? json_response(404, {{"error", "Unknown job."}})
                                        : json_response(200, {{"id", 9}, {"state", "done"}, {"result", update_job}});
        if (r.query == "id=8")
            return json_response(200, {{"id", 8}, {"state", "done"},
                                       {"result", start_fails ? nlohmann::json{{"ok", false}, {"error", "x-start-failed"}}
                                                              : nlohmann::json{{"ok", true}, {"state", "running"}}}});
        if (!job_stages.empty()) {
            const std::string stage = job_stages.front();
            job_stages.erase(job_stages.begin());
            return json_response(200, {{"id", 7}, {"state", "running"}, {"stage", stage}});
        }
        const nlohmann::json result = !job_result.is_null() ? job_result
                                    : stop_ok ? nlohmann::json{{"ok", true}, {"state", "stopped"}}
                                              : nlohmann::json{{"ok", false}, {"error", "x-stop-failed"}};
        return json_response(200, {{"id", 7}, {"state", "done"}, {"result", result}});
    }});
    router.add({"GET", "/api/forwards", [&](const HttpRequest& r, const nlohmann::json&) {
        record(r);
        return json_response(200, {{"ports", {3000, 5173}}});
    }});
    router.add({"POST", "/api/vm/keepalive", [&](const HttpRequest& r, const nlohmann::json&) {
        record(r);
        return json_response(200, {{"ok", true}});
    }});
    std::atomic<bool> no_instances{false};   // a fresh install: no --name needed
    std::atomic<bool> quince_list{false};   // P4 C1: the GPU column
    // P3 L1
    router.add({"GET", "/api/instances", [&](const HttpRequest& r, const nlohmann::json&) {
        record(r);
        if (no_instances) return json_response(200, {{"default", ""}, {"instances", nlohmann::json::array()}});
        if (quince_list) return json_response(200, {{"default", "quince-default"},
            {"instances", {{{"name", "quince-default"}, {"state", "running"}, {"macos", "tahoe"}, {"graphics", "reims-vgpu"}},
                           {{"name", "seq-1"}, {"state", "stopped"}, {"macos", "sequoia"}, {"graphics", "vmware-svga"}}}}});
        return json_response(200, {{"default", "wsmac-default"},
            {"instances", {{{"name", "wsmac-default"}, {"state", "running"}, {"macos", "tahoe"}, {"ready", true}},
                           {{"name", "sonoma-2"}, {"state", "stopped"}, {"macos", "sonoma"}, {"ready", false}}}}});
    }});
    router.add({"GET", "/api/versions", [&](const HttpRequest& r, const nlohmann::json&) {
        record(r);
        return json_response(200, {{"online", false},
            {"versions", {{{"slug", "tahoe"}, {"name", "macOS Tahoe"}, {"supported", true}, {"graphics", "reims-vgpu"}},
                          {{"slug", "sequoia"}, {"name", "macOS Sequoia"}, {"supported", true}, {"graphics", "vmware-svga"}},
                          {{"slug", "sonoma"}, {"name", "macOS Sonoma"}, {"supported", true}, {"graphics", "vmware-svga"}},
                          {{"slug", "ventura"}, {"name", "macOS Ventura"}, {"supported", false}, {"graphics", "vmware-svga"}},
                          {{"slug", "nogpu"}, {"name", "macOS X"}, {"supported", true}}}}});
    }});
    // H11-2
    router.add({"GET", "/api/usb/devices", [&](const HttpRequest& r, const nlohmann::json&) {
        record(r);
        return json_response(200, {{"ok", true},
            {"devices", {{{"bus", 1}, {"address", 9}, {"product", 0x1001}, {"vendor", 0x303A}, {"kind", "serial"}, {"port", "4"}, {"attached", true}},
                         {{"bus", 2}, {"address", 3}, {"product", 0x12A8}, {"vendor", 0x05AC}, {"kind", "apple"}, {"port", ""}, {"attached", false}},
                         {{"bus", 1}, {"address", 4}, {"product", 0x0610}, {"vendor", 0x05E3}, {"kind", ""}, {"port", "3"}, {"attached", false},
                          {"offered", false}, {"refused", "it is a USB hub"}}}}});
    }});
    // C0 (L-314): the file-access probe answers from this list, one state per GET.
    std::vector<std::string> fa_states;
    std::atomic<int> fa_opens{0};
    router.add({"GET", "/api/settings/file-access", [&](const HttpRequest& r, const nlohmann::json&) {
        record(r);
        std::lock_guard<std::mutex> l(mu);
        std::string s = fa_states.empty() ? "unknown" : fa_states.front();
        if (fa_states.size() > 1) fa_states.erase(fa_states.begin());
        return json_response(200, {{"state", s}});
    }});
    router.add({"POST", "/api/settings/file-access/open", [&](const HttpRequest& r, const nlohmann::json&) {
        record(r);
        ++fa_opens;
        return json_response(200, {{"ok", true}});
    }});
    std::string default_body;
    router.add({"POST", "/api/instances/default", [&](const HttpRequest& r, const nlohmann::json& j) {
        record(r);
        default_body = j.dump();
        if (j.value("name", "") == "nope") return json_response(404, {{"ok", false}, {"error", "No instance named nope."}});
        if (j.value("name", "") == "busy-2") return json_response(409, {{"ok", false}, {"error", "Busy, try again."}});
        return json_response(200, {{"ok", true}});
    }});
    router.add({"POST", "/api/vm/terminate", [&](const HttpRequest& r, const nlohmann::json&) {
        record(r);
        return json_response(200, {{"ok", true}, {"state", "stopped"}});
    }});
    // P3 H2: setup as wsmacd runs it. The instance name picks the fake's script.
    std::string begin_body, setup_mode;
    std::atomic<int> polls{0};
    router.add({"POST", "/api/setup/begin", [&](const HttpRequest& r, const nlohmann::json& j) {
        record(r);
        begin_body = j.dump();
        if (j.value("macos", "") == "ventura")
            return json_response(400, {{"ok", false}, {"error", "Unknown or unsupported macOS version: ventura."}});
        setup_mode = j.value("instance", "");
        if (setup_mode == "busy-1")
            return json_response(409, {{"ok", false}, {"error", "Stop wsmac-default first: only one macOS runs at a time."}});
        polls = 0;
        return json_response(200, {{"ok", true}});
    }});
    // P4 D2: the developer tools job; its result is job_result (GET /api/jobs).
    router.add({"POST", "/api/devtools/install", [&](const HttpRequest& r, const nlohmann::json& j) {
        record(r);
        if (!j.value("accept_license", false)) return json_response(400, {{"ok", false}, {"error", "no consent"}});
        return json_response(202, {{"job", 7}});
    }});
    // P4 K1, V1 and P5 Q1: jobs answer from job_result; the body is kept.
    std::string last_body;
    for (const char* path : {"/api/keychain/import", "/api/keychain/unlock", "/api/instances/snapshot", "/api/instances/export", "/api/diagnostics/export"})
        router.add({"POST", path, [&](const HttpRequest& r, const nlohmann::json& j) {
            record(r);
            last_body = j.dump();
            return json_response(202, {{"job", 7}});
        }});
    router.add({"POST", "/api/instances/clone", [&](const HttpRequest& r, const nlohmann::json& j) {   // P4 C1
        record(r);
        if (j.value("new_name", "") == "busy") return json_response(409, {{"ok", false}, {"error", "Busy, try again."}});
        if (j.value("new_name", "") == "taken") return json_response(409, {{"ok", false}, {"error", "An instance named taken exists."}});
        if (j.value("new_name", "") == "down") return json_response(503, {{"ok", false}, {"error", "Busy, try again."}});
        return json_response(200, {{"ok", true}});
    }});
    router.add({"GET", "/api/instances/snapshots", [&](const HttpRequest& r, const nlohmann::json&) {
        record(r);
        return json_response(200, {{"ok", true}, {"snapshots", {"clean", "xcode"}}});
    }});
    router.add({"POST", "/api/quit", [&](const HttpRequest& r, const nlohmann::json&) {
        record(r);
        return json_response(202, {{"ok", true}});
    }});
    // P4 X1: the app installer; three status polls, the last one done (ok unless the file says fail).
    std::string xcode_body;
    int xcode_polls = 0;
    router.add({"POST", "/api/apps/install", [&](const HttpRequest& r, const nlohmann::json& j) {
        record(r);
        xcode_body = j.dump();
        xcode_polls = 0;
        return json_response(200, {{"ok", true}, {"job", 4}});
    }});
    router.add({"GET", "/api/apps/install/status", [&](const HttpRequest&, const nlohmann::json&) {
        const int n = ++xcode_polls;
        const bool failing = xcode_body.find("fail") != std::string::npos;
        if (n < 3) return json_response(200, {{"job", 4}, {"done", false}, {"stage", n == 1 ? "Copying Xcode.xip" : "Unpacking Xcode"}});
        return json_response(200, {{"job", 4}, {"done", true}, {"ok", !failing}, {"stage", "Unpacking Xcode"},
                                   {"error", failing ? "Couldn't install Xcode: Xcode.app is built only for Apple silicon Macs" : ""}});
    }});
    router.add({"GET", "/api/setup/progress", [&](const HttpRequest&, const nlohmann::json&) {
        const int n = ++polls;
        if (n <= 2 || setup_mode == "cancel-1")   // the same state twice: printed once
            return json_response(200, {{"state", "downloading"}, {"percent", 10.4}, {"title", "Downloading macOS from Apple"},
                                        {"detail", "About 19.7 GB"}, {"error", ""}, {"busy", true}, {"instance", setup_mode}});
        if (setup_mode == "fail-1")
            return json_response(200, {{"state", "failed"}, {"percent", 10.4}, {"title", "Downloading macOS from Apple"},
                                        {"detail", "About 19.7 GB"}, {"error", "x-setup-failed"}, {"busy", false}});
        return json_response(200, {{"state", "ready"}, {"percent", 100}, {"title", "macOS is ready"}, {"detail", ""},
                                    {"error", ""}, {"busy", false}});
    }});
    router.add({"POST", "/api/setup/cancel", [&](const HttpRequest& r, const nlohmann::json&) {
        record(r);
        return json_response(200, {{"ok", true}});
    }});
    // G1: --config over the wsmacconfig routes, as quinced answers them.
    std::vector<nlohmann::json> config_posts;
    router.add({"GET", "/api/settings/wsmacconfig", [&](const HttpRequest& r, const nlohmann::json&) {
        record(r);
        return json_response(200, {{"path", "/home/u/.config/quince/quince.conf"},
                                   {"values", {{"network.localhostForwarding", true}, {"user.default", "wsm"}}}, {"interop_allow", {"xdg-open", "code"}},
                                   {"applies", {{"network.localhostForwarding", "next-start"}, {"user.default", "now"}}}});
    }});
    router.add({"POST", "/api/settings/wsmacconfig", [&](const HttpRequest& r, const nlohmann::json& j) {
        record(r);
        { std::lock_guard<std::mutex> l(mu); config_posts.push_back(j); }
        if (j.value("key", "") == "bogus.key") return json_response(400, {{"ok", false}, {"error", "bogus.key: this setting cannot be changed here"}});
        return json_response(200, {{"ok", true}, {"applies", j.value("key", "") == "user.default" ? "now" : "next-start"}});
    }});
    wsm::http::HttpServer server(router);
    std::string err;
    CHECK(server.listen(port, err));
    server.start();

    auto st = ctl({"--status"}, tok, port);
    CHECK(st.rc == 0 && has(st.out, "running") && has(st.out, "53223"));
    CHECK(has(st.out, "Forwarded ports: 3000, 5173"));
    CHECK(!has(st.out, "Graphics device lost"));
    gpu_lost = true;   // P7: reims lost its GPU device; only a restart of macOS brings it back
    CHECK(has(ctl({"--status"}, tok, port).out, "Graphics device lost: restart macOS (quince --shutdown, then open an app).\n"));
    gpu_lost = false;
    auto bad = ctl({"--status"}, std::string(64, 'b'), port);
    CHECK(bad.rc == 1 && has(bad.err, "token"));

    auto sd = ctl({"--shutdown"}, tok, port);
    CHECK(sd.rc == 0 && calls.back() == "POST /api/vm/stop");
    stop_ok = false;
    auto sdf = ctl({"--shutdown"}, tok, port);
    CHECK(sdf.rc == 1 && has(sdf.err, "x-stop-failed"));
    auto tm = ctl({"--terminate"}, tok, port);
    CHECK(tm.rc == 0 && calls.back() == "POST /api/vm/terminate");

    // L-219: /api/vm/start's job ends when QEMU runs; a session waits until the guest's SSH is up.
    CHECK(wsmac::wait_for_guest(tok, port, 3000));
    // V2 T2: the session then uses the instance wsmacd runs (its port and key), not wsmac-default.
    CHECK(wsm::runtime::active_instance("/nonexistent-root") == "sequoia-t");
    {   // L-302: the guest's SSH port is the one wsmacd reports for that instance, not a local vm.toml.
        uint16_t ssh_port = 0;
        CHECK(wsmac::wait_for_guest(tok, port, 3000, &ssh_port) && ssh_port == 53223);
    }
    {   // L-317: --ssh-proxy <name> serves only the instance wsmacd works on. Another one is refused
        // before anything starts, and the error names the way out.
        std::ostringstream perr;
        stop_ok = true;   // the fake's jobs answer ok again (the --shutdown check above made them fail)
        const size_t before = calls.size();
        CHECK(!wsmac::ssh_proxy_port(std::string("tahoe-2"), tok, port, 3000, perr));
        CHECK(has(perr.str(), "tahoe-2") && has(perr.str(), "sequoia-t") && has(perr.str(), "quince --set-default tahoe-2"));
        CHECK(std::find(calls.begin() + static_cast<std::ptrdiff_t>(before), calls.end(), "POST /api/vm/start") == calls.end());
        CHECK(wsmac::ssh_proxy_port(std::string("sequoia-t"), tok, port, 3000, perr) == std::optional<uint16_t>(53223));
        CHECK(wsmac::ssh_proxy_port(std::nullopt, tok, port, 3000, perr) == std::optional<uint16_t>(53223));   // an old entry: whichever runs
    }
    guest_up = false;
    {
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(!wsmac::wait_for_guest(tok, port, 1500));
        const auto took = std::chrono::steady_clock::now() - t0;
        CHECK(took >= std::chrono::milliseconds(1400) && took < std::chrono::milliseconds(4000));
    }
    std::thread later([&] { std::this_thread::sleep_for(std::chrono::milliseconds(700)); guest_up = true; });
    CHECK(wsmac::wait_for_guest(tok, port, 10000));
    later.join();
    // L-228: QEMU crashed during boot (WHPX VP exit, state "paused"): the wait asks for a start again.
    guest_up = false;
    paused = true;
    CHECK(wsmac::wait_for_guest(tok, port, 10000));
    CHECK(std::find(calls.begin(), calls.end(), "POST /api/vm/start") != calls.end());
    // L-230: after a cut session, wsmacd's view: up only while running with the guest connected.
    paused = false;
    guest_up = true;
    CHECK(wsmac::guest_still_running(tok, port));
    guest_up = false;
    CHECK(!wsmac::guest_still_running(tok, port));
    guest_up = true;
    paused = true;   // state "paused" even with the helper still listed
    CHECK(!wsmac::guest_still_running(tok, port));
    paused = false;
    guest_up = true;
    CHECK(wsmac::guest_still_running(tok, free_port()));   // wsmacd silent: the ssh probe's word stands
    CHECK(wsmac::heartbeat_once(tok, port) && calls.back() == "POST /api/vm/keepalive");
    {   // The heartbeat thread posts at once and stops promptly when destroyed.
        const auto before = calls.size();
        const auto t0 = std::chrono::steady_clock::now();
        { wsmac::Heartbeat hb(tok, port); std::this_thread::sleep_for(std::chrono::milliseconds(300)); }
        CHECK(calls.size() == before + 1 && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(1));   // P2 B3: brief bound 1 s
    }
    {   // L2: a wsmacd that accepts but never answers holds one heartbeat for about 2 s at most.
        const int silent = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        bind(silent, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        listen(silent, 4);
        socklen_t len = sizeof(addr);
        getsockname(silent, reinterpret_cast<sockaddr*>(&addr), &len);
        const auto t0 = std::chrono::steady_clock::now();
        const bool beat = wsmac::heartbeat_once(tok, ntohs(addr.sin_port));
        const auto took = std::chrono::steady_clock::now() - t0;
        close(silent);
        CHECK(!beat && took < std::chrono::milliseconds(3000));
    }

    {   // P4 C1: GPU column, absolute archive paths, exit codes
        quince_list = true;
        auto lv = ctl({"-l", "-v"}, tok, port);
        quince_list = false;
        CHECK(has(lv.out, "* quince-default  Running                 tahoe      reims Metal\n") && has(lv.out, "  seq-1           Stopped                 sequoia    fallback\n"));
        const auto saved = std::filesystem::current_path();
        const char* td = std::getenv("TMPDIR");
        const auto w = std::filesystem::path(td ? td : ".") / "c1-w";
        std::filesystem::create_directories(w);
        std::filesystem::current_path(w);
        auto ex = ctl({"--export", "a", "rel.tar"}, tok, port);
        std::filesystem::current_path(saved);
        CHECK(ex.rc == 0 && nlohmann::json::parse(last_body).at("file") == (std::filesystem::absolute(w) / "rel.tar").string());
        CHECK(ctl({"--clone", "a", "busy"}, tok, port).rc == 5 && ctl({"--clone", "a", "down"}, tok, port).rc == 5);
        CHECK(ctl({"--clone", "a", "taken"}, tok, port).rc == 1);   // another 409 is a refusal
        CHECK(ctl({"-l"}, tok, free_port()).rc == 255 && ctl({"-l", "-o"}, tok, free_port()).rc == 255 && ctl({"--shutdown"}, tok, free_port()).rc == 255);
        CHECK(ctl({"--clone", "a", "b"}, tok, port).rc == 0);
        CHECK(ctl({"--snapshot", "a"}, tok, free_port()).rc == 255);
        std::filesystem::remove_all(w);
    }

    {   // P3 L1
        auto lv = ctl({"-l", "-v"}, tok, port);
        CHECK(lv.rc == 0 && has(lv.out, "  NAME            STATE      READY        MACOS      GPU\n"));
        CHECK(has(lv.out, "* wsmac-default   Running    Ready        tahoe\n") && has(lv.out, "  sonoma-2        Stopped    Needs repair sonoma\n"));
        auto l = ctl({"-l"}, tok, port);
        CHECK(l.rc == 0 && has(l.out, "* wsmac-default\n") && has(l.out, "  sonoma-2\n") && !has(l.out, "Running"));
        auto on = ctl({"--list", "--online"}, tok, port);
        CHECK(on.rc == 0 && on.out == ctl({"-l", "-o"}, tok, port).out);
        // Round 6 C3: the GPU label comes from "graphics" only; none gives an empty cell.
        CHECK(on.out == "  NAME       FRIENDLY NAME   GPU\n"
                        "  tahoe      macOS Tahoe     reims Metal\n"
                        "  sequoia    macOS Sequoia   fallback\n"
                        "  sonoma     macOS Sonoma    fallback\n"
                        "  ventura    macOS Ventura (not supported yet) fallback\n"
                        "  nogpu      macOS X         \n");
        auto usb = ctl({"--list", "--usb"}, tok, port);   // H11-2
        CHECK(usb.rc == 0 && has(usb.out, "  ID         KIND       WHERE        STATE\n"));
        CHECK(has(usb.out, "  303a:1001  serial     1:port 4     attached\n") && has(usb.out, "  05ac:12a8  apple      2:addr 3     -\n"));
        CHECK(has(usb.out, "  05e3:0610             1:port 3     refused: it is a USB hub\n"));   // U-1
        auto sd = ctl({"--set-default", "sonoma-2"}, tok, port);
        CHECK(sd.rc == 0 && default_body == R"({"name":"sonoma-2"})");
        auto nope = ctl({"--set-default", "nope"}, tok, port);
        CHECK(nope.rc == 1 && has(nope.err, "No instance named nope."));
        auto busy_sd = ctl({"--set-default", "busy-2"}, tok, port);   // final review I2: 409 busy exits 5, as everywhere
        CHECK(busy_sd.rc == 5 && has(busy_sd.err, "Busy, try again."));
    }

    {   // P3 H2: quince --install drives /api/setup/begin and /api/setup/progress.
        auto install = [&](const Args& a, bool cancel_now = false) {
            const auto parsed = wsmac::parse_args(a);
            std::ostringstream out, err;
            std::atomic<bool> cancelled{cancel_now};
            const int rc = wsmac::run_install(parsed.opt, tok, port, out, err, &cancelled, std::chrono::milliseconds(20));
            return Out{rc, out.str(), err.str()};
        };
        const auto before = calls.size();
        auto nolic = install({"--install", "--name", "ok-1"});
        CHECK(nolic.rc == 3 && calls.size() == before && has(nolic.err, "https://www.apple.com/legal/sla/") &&
              has(nolic.err, "--accept-license"));
        auto unnamed = install({"--install", "--accept-license"});   // the fake lists two instances already
        CHECK(unnamed.rc == 2 && has(unnamed.err, "--name"));
        auto installed = install({"--install", "--name", "wsmac-default", "--accept-license"});
        CHECK(installed.rc == 2 && has(installed.err, "already installed"));
        auto ventura = install({"--install", "--version", "ventura", "--name", "v-1", "--accept-license"});
        CHECK(ventura.rc == 4 && has(ventura.err, "Unknown or unsupported macOS version: ventura."));
        no_instances = true;
        auto sonoma = install({"--install", "--version", "sonoma", "--accept-license"});
        CHECK(sonoma.rc == 0 && nlohmann::json::parse(begin_body) ==
              nlohmann::json({{"license_accepted", true}, {"macos", "sonoma"}, {"via", "quince --install --accept-license"}}));
        CHECK(install({"--install", "--version", "ventura", "--accept-license"}).rc == 4);
        no_instances = false;
        auto busy = install({"--install", "--name", "busy-1", "--accept-license"});
        CHECK(busy.rc == 5 && has(busy.err, "only one macOS runs at a time"));
        auto ok = install({"--install", "--name", "ok-1", "--accept-license"});
        CHECK(ok.rc == 0 && ok.out == "[ 10%] Downloading macOS from Apple: About 19.7 GB\n[100%] macOS is ready\n");
        {   // L-308: each progress line is flushed (redirected stdout showed none for 30 min).
            FlushCount buf;
            std::ostream out(&buf);
            std::ostringstream e;
            std::atomic<bool> no{false};
            const auto parsed = wsmac::parse_args({"--install", "--name", "ok-1", "--accept-license"});
            CHECK(wsmac::run_install(parsed.opt, tok, port, out, e, &no, std::chrono::milliseconds(20)) == 0);
            CHECK(buf.syncs >= 2);
        }
        const auto body = nlohmann::json::parse(begin_body);
        CHECK(body.at("license_accepted") == true && body.at("via") == "quince --install --accept-license");
        CHECK(body.at("macos") == "tahoe" && body.at("instance") == "ok-1");
        CHECK(!body.contains("allow_unsupported"));
        auto t2 = install({"--install", "--version", "sequoia", "--name", "ok-1", "--allow-unsupported", "--accept-license"});
        CHECK(t2.rc == 0);
        const auto t2_body = nlohmann::json::parse(begin_body);
        CHECK(t2_body.at("macos") == "sequoia" && t2_body.at("allow_unsupported") == true);
        auto failed = install({"--install", "--name", "fail-1", "--accept-license"});
        CHECK(failed.rc == 1 && has(failed.err, "x-setup-failed"));
        {   // P4 D2: --install --devtools posts the developer tools job only after setup is ready.
            { std::lock_guard<std::mutex> l(mu); job_result = {{"ok", true}, {"clt", "26.1"}, {"port", "2.12.7"}}; }
            const auto at = calls.size();
            auto dt = install({"--install", "--name", "ok-1", "--accept-license", "--devtools"});
            CHECK(dt.rc == 0 && has(dt.out, "macOS is ready\n") && has(dt.out, "Command Line Tools 26.1 and MacPorts 2.12.7 are installed."));
            const std::vector<std::string> seen(calls.begin() + static_cast<std::ptrdiff_t>(at), calls.end());
            const auto begin = std::find(seen.begin(), seen.end(), "POST /api/setup/begin");
            const auto tools = std::find(seen.begin(), seen.end(), "POST /api/devtools/install");
            CHECK(begin != seen.end() && tools != seen.end() && begin < tools);
            const auto at_fail = calls.size();
            auto nodt = install({"--install", "--name", "fail-1", "--accept-license", "--devtools"});
            CHECK(nodt.rc == 1 && std::count(calls.begin() + static_cast<std::ptrdiff_t>(at_fail), calls.end(),
                                             std::string("POST /api/devtools/install")) == 0);
            // Each stage once, also when two polls in a row report the same one (X2-m1).
            { std::lock_guard<std::mutex> l(mu); job_stages = {"Installing the Command Line Tools.", "Installing the Command Line Tools.", "Installing MacPorts."}; }
            guest_up = false;   // FW I-1: macOS is not running; --devtools starts it before the job
            const auto at_dt = calls.size();
            auto good = ctl({"--devtools", "--accept-license"}, tok, port);
            CHECK(good.rc == 0 && good.out == "Installing the Command Line Tools.\nInstalling MacPorts.\n"
                                              "Command Line Tools 26.1 and MacPorts 2.12.7 are installed.\n");
            {
                const std::vector<std::string> dt_seen(calls.begin() + static_cast<std::ptrdiff_t>(at_dt), calls.end());
                const auto vm_start = std::find(dt_seen.begin(), dt_seen.end(), "POST /api/vm/start");
                const auto dt_job = std::find(dt_seen.begin(), dt_seen.end(), "POST /api/devtools/install");
                CHECK(vm_start != dt_seen.end() && dt_job != dt_seen.end() && vm_start < dt_job);
            }
            start_fails = true;
            guest_up = false;
            const auto at_nostart = calls.size();
            auto nostart = ctl({"--devtools", "--accept-license"}, tok, port);
            CHECK(nostart.rc == 255 && has(nostart.err, "the macOS runtime didn't start") &&
                  std::count(calls.begin() + static_cast<std::ptrdiff_t>(at_nostart), calls.end(),
                             std::string("POST /api/devtools/install")) == 0);
            start_fails = false;
            guest_up = true;
            { std::lock_guard<std::mutex> l(mu); job_result = {{"ok", false}, {"error", "MacPorts' installer has the wrong SHA-256 (00)."}}; }
            auto bad = ctl({"--devtools", "--accept-license"}, tok, port);
            CHECK(bad.rc == 1 && has(bad.err, "wrong SHA-256"));
            // L-405: quince waits longer than quinced's 3-hour devtools limit, so the job's own error is shown.
            static_assert(wsmac::kDevtoolsWaitMs > 3u * 60 * 60 * 1000);
            { std::lock_guard<std::mutex> l(mu); job_result = nullptr; }
        }
        {   // P4 X1: --xcode-install sends the consent and the iOS platform, prints each stage once.
            const auto dir = std::filesystem::temp_directory_path() / ("wsmac-xcode-" + std::to_string(getpid()));
            std::filesystem::create_directories(dir);
            std::ofstream(dir / "Xcode_26.6_Universal.xip") << "x";
            std::ofstream(dir / "fail.xip") << "x";
            const auto xcode = [&](const std::string& file) {
                const auto parsed = wsmac::parse_args({"--xcode-install", (dir / file).string(), "--accept-license"});
                std::ostringstream out, err;
                const int rc = wsmac::run_xcode_install(parsed.opt, tok, port, out, err, std::chrono::milliseconds(5));
                return Out{rc, out.str(), err.str()};
            };
            auto ok = xcode("Xcode_26.6_Universal.xip");
            const auto xb = nlohmann::json::parse(xcode_body);
            CHECK(ok.rc == 0 && ok.out == "Copying Xcode.xip\nUnpacking Xcode\nXcode is installed.\n");
            CHECK(xb.at("accept_license") == true && xb.at("ios_platform") == true && xb.at("open_after") == false &&
                  has(xb.at("path").get<std::string>(), "Xcode_26.6_Universal.xip"));
            auto bad = xcode("fail.xip");
            CHECK(bad.rc == 1 && has(bad.err, "only for Apple silicon"));
            auto missing = xcode("none.xip");
            CHECK(missing.rc == 1 && has(missing.err, "was not found"));
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
        }
        {   // P4 K1: the import posts the file and the password (from main, never argv).
            { std::lock_guard<std::mutex> l(mu); job_result = {{"ok", true}, {"result", "identity WSMac Test Signing"}}; }
            auto parsed = wsmac::parse_args({"--keychain-import", "/home/u/certs/dev.p12"});
            parsed.opt.password = "p12-secret";
            std::ostringstream out, err;
            CHECK(wsmac::run_control(parsed.opt, tok, port, out, err) == 0 && out.str() == "Imported identity WSMac Test Signing.\n");
            const auto kb = nlohmann::json::parse(last_body);
            CHECK(kb.at("file") == "/home/u/certs/dev.p12" && kb.at("password") == "p12-secret");
            { std::lock_guard<std::mutex> l(mu); job_result = {{"ok", true}, {"result", "unlocked"}}; }
            auto unlock = ctl({"--keychain-unlock"}, tok, port);
            CHECK(unlock.rc == 0 && unlock.out == "The login keychain is unlocked.\n");
            // P4 V1
            auto list = ctl({"--snapshot", "wsmac-default"}, tok, port);
            CHECK(list.rc == 0 && list.out == "clean\nxcode\n" && calls.back() == "GET /api/instances/snapshots");
            { std::lock_guard<std::mutex> l(mu); job_result = {{"ok", true}}; }
            auto take = ctl({"--restore", "wsmac-default", "clean"}, tok, port);
            CHECK(take.rc == 0 && nlohmann::json::parse(last_body) ==
                  nlohmann::json({{"name", "wsmac-default"}, {"snapshot", "clean"}, {"action", "restore"}}));
            { std::lock_guard<std::mutex> l(mu); job_result = {{"ok", false}, {"error", "Stop wsmac-default first."}}; }
            auto refused = ctl({"--snapshot", "wsmac-default", "clean"}, tok, port);
            CHECK(refused.rc == 1 && has(refused.err, "Stop wsmac-default first.") &&
                  nlohmann::json::parse(last_body).at("action") == "create");
            { std::lock_guard<std::mutex> l(mu); job_result = nullptr; }
            // P6 U4: --export-diagnostics posts an absolute "dir" (none for the default) and prints the path.
            { std::lock_guard<std::mutex> l(mu); job_result = {{"ok", true}, {"path", "/home/u/Downloads/quince-diagnostics-1.tar.gz"}}; }
            auto diag = ctl({"--export-diagnostics"}, tok, port);
            CHECK(diag.rc == 0 && diag.out == "Saved diagnostics to /home/u/Downloads/quince-diagnostics-1.tar.gz\n" &&
                  nlohmann::json::parse(last_body) == nlohmann::json::object());
            auto rel = ctl({"--export-diagnostics", "reports"}, tok, port);
            CHECK(rel.rc == 0 && nlohmann::json::parse(last_body).at("dir") == (std::filesystem::current_path() / "reports").string());
            { std::lock_guard<std::mutex> l(mu); job_result = {{"ok", false}, {"error", "Choose an existing folder for the report."}}; }
            auto nodir = ctl({"--export-diagnostics", "/nope"}, tok, port);
            CHECK(nodir.rc == 1 && has(nodir.err, "Choose an existing folder"));
            { std::lock_guard<std::mutex> l(mu); job_result = nullptr; }
            // Auto-update: --update --check reports; --update installs only a newer signed release.
            const auto set_update = [&](nlohmann::json st, nlohmann::json job) {
                std::lock_guard<std::mutex> l(mu);
                update_status = std::move(st);
                update_job = std::move(job);
            };
            const nlohmann::json none = {{"current", "0.3.0"}, {"latest", ""}, {"available", false}, {"is_signed", false},
                                         {"page_url", ""}, {"error", nullptr}, {"staged", false}};
            nlohmann::json newer = none;
            newer.update({{"latest", "9.8.7"}, {"available", true}, {"is_signed", true}, {"page_url", "https://github.com/xzZero/Quince/releases/tag/v9.8.7"}});
            set_update(none, nullptr);
            auto up = ctl({"--update", "--check"}, tok, port);
            CHECK(up.rc == 0 && up.out == "Quince 0.3.0 is up to date.\n" && calls.back() == "POST /api/update/check");
            up = ctl({"--update"}, tok, port);
            CHECK(up.rc == 0 && up.out == "Quince 0.3.0 is up to date.\n" && calls.back() == "POST /api/update/check");
            set_update(newer, nullptr);
            up = ctl({"--update", "--check"}, tok, port);
            CHECK(up.rc == 0 && up.out == "Quince 9.8.7 is available (https://github.com/xzZero/Quince/releases/tag/v9.8.7).\n" &&
                  calls.back() == "POST /api/update/check");
            nlohmann::json unsigned_rel = newer;
            unsigned_rel["is_signed"] = false;
            set_update(unsigned_rel, nullptr);
            up = ctl({"--update"}, tok, port);
            CHECK(up.rc == 1 && has(up.err, "Quince 9.8.7 is available. It isn't signed, so Quince won't install it: download it from the release page.") &&
                  calls.back() == "POST /api/update/check");
            nlohmann::json failed = none;
            failed["error"] = "Quince couldn't reach GitHub to check for updates. It tries again tomorrow.";
            set_update(failed, nullptr);
            up = ctl({"--update", "--check"}, tok, port);
            CHECK(up.rc == 1 && has(up.err, "couldn't reach GitHub") && up.out.empty());
            set_update(newer, {{"ok", true}, {"version", "9.8.7"}, {"staged", true}});
            up = ctl({"--update"}, tok, port);
            CHECK(up.rc == 0 && calls.back() == "POST /api/update/install" &&
                  has(up.out, "Downloading and verifying Quince 9.8.7") && has(up.out, "Quince 9.8.7 is ready. Applies when macOS next shuts down."));
            set_update(newer, {{"ok", true}, {"version", "9.8.7"}, {"staged", false}});
            up = ctl({"--update"}, tok, port);
            CHECK(up.rc == 0 && has(up.out, "Quince 9.8.7 is installed."));
            set_update(newer, {{"ok", false}, {"error", "Quince 9.8.7 wasn't installed: the download or its check failed. Nothing was changed."}});
            up = ctl({"--update"}, tok, port);
            CHECK(up.rc == 1 && has(up.err, "Nothing was changed."));
            // The service restarts as the install's last step, so the job can be lost: the new service's version tells.
            set_update(newer, nullptr);   // /api/health answers 9.8.7
            up = ctl({"--update"}, tok, port);
            CHECK(up.rc == 0 && has(up.out, "Quince 9.8.7 is installed.") && calls.back() == "GET /api/health");
            // One update at a time: a second --update while one runs says so.
            update_busy = true;
            up = ctl({"--update"}, tok, port);
            CHECK(up.rc == 1 && has(up.err, "An update is already running.") && calls.back() == "POST /api/update/install");
            update_busy = false;
            // --rollback runs the installed AppImage's verb; without APPIMAGE there is none.
            std::ostringstream rb;
            CHECK(wsmac::update_rollback(nullptr, rb) == 1 && has(rb.str(), "run it from the installed Quince"));
            // P5 Q1: waits for this install's wsmacd to exit; a deadline ends the wait.
            int probes = 0;
            std::ostringstream qo, qe;
            CHECK(wsmac::run_quit(tok, port, qo, qe, [&] { return ++probes < 3; }, std::chrono::milliseconds(5000)) == 0 &&
                  calls.back() == "POST /api/quit" && has(qo.str(), "Quince has quit."));
            std::ostringstream so, se;
            CHECK(wsmac::run_quit(tok, port, so, se, [] { return true; }, std::chrono::milliseconds(50)) == 1 &&
                  has(se.str(), "still running"));
        }
        auto cancel = install({"--install", "--name", "cancel-1", "--accept-license"}, true);
        CHECK(cancel.rc == 130 && calls.back() == "POST /api/setup/cancel" && has(cancel.out, "Setup cancelled; your download is kept."));
    }

    {   // C0 (L-314): --enable-file-access / --disable-file-access only open the pane and wait.
        auto fa = [&](const Args& a, std::vector<std::string> states, int polls = 5) {
            { std::lock_guard<std::mutex> l(mu); fa_states = std::move(states); }
            const auto parsed = wsmac::parse_args(a);
            std::ostringstream out, err;
            const int rc = wsmac::run_file_access(parsed.opt, tok, port, out, err, std::chrono::milliseconds(5), polls);
            return Out{rc, out.str(), err.str()};
        };
        CHECK(wsmac::parse_args({"--enable-file-access"}).opt.verb == wsmac::Verb::FileAccess);
        CHECK(!wsmac::parse_args({"--disable-file-access"}).opt.file_access_on);
        CHECK(!wsmac::parse_args({"--enable-file-access", "-u", "x"}).error.empty());
        // Already on: nothing is opened.
        auto already = fa({"--enable-file-access"}, {"on"});
        CHECK(already.rc == 0 && fa_opens == 0 && has(already.out, "Full Disk Access for remote logins): on"));
        // off, off, then on: the pane opens once, the steps and the risk are printed, exit 0.
        auto turned = fa({"--enable-file-access"}, {"off", "off", "on"});
        CHECK(turned.rc == 0 && fa_opens == 1);
        CHECK(has(turned.out, "Privacy & Security > Full Disk Access") && has(turned.out, "/usr/libexec/sshd-keygen-wrapper") &&
              has(turned.out, "If your macOS shows \"Allow full disk access for remote users\"") && has(turned.out, "read all of its files"));
        CHECK(has(turned.out, "File access for quince: on\n"));
        // Never changed within the wait: exit 1 and say so.
        auto waited = fa({"--enable-file-access"}, {"off"}, 3);
        CHECK(waited.rc == 1 && fa_opens == 2 && has(waited.out, "still off"));
        // Disable: the same flow, the other way.
        auto off = fa({"--disable-file-access"}, {"on", "off"});
        CHECK(off.rc == 0 && fa_opens == 3 && has(off.out, "Privacy & Security > Full Disk Access, turn off sshd-keygen-wrapper") && !has(off.out, "read all of its files"));
    }

    {   // L-321: a move on the same drive renames and leaves no old copy, so --delete-old is not offered.
        { std::lock_guard<std::mutex> l(mu); job_result = {{"ok", true}, {"path", "/mnt/new/Quince-Runtime"}, {"same_volume", true}}; }
        auto same = ctl({"--move-storage", "/mnt/new"}, tok, port);
        CHECK(same.rc == 0 && has(same.out, "The storage is now in /mnt/new/Quince-Runtime.") && !has(same.out, "--delete-old"));
        { std::lock_guard<std::mutex> l(mu); job_result = {{"ok", true}, {"path", "/mnt/other/Quince-Runtime"}, {"same_volume", false}}; }
        auto copy = ctl({"--move-storage", "/mnt/other"}, tok, port);
        CHECK(copy.rc == 0 && has(copy.out, "quince --move-storage --delete-old"));
        { std::lock_guard<std::mutex> l(mu); job_result = nullptr; }
    }

    auto ver = ctl({"--version"}, tok, port);
    CHECK(ver.rc == 0 && has(ver.out, "Quince version: 0.3.0-rc.3") && has(ver.out, "quinced: 9.8.7"));
    {   // G1: quince --config list | get | set.
        auto list = ctl({"--config", "list"}, tok, port);
        CHECK(list.rc == 0 && has(list.out, "# /home/u/.config/quince/quince.conf\n") &&
              has(list.out, "network.localhostForwarding = true\n") && has(list.out, "user.default = wsm\n"));
        auto get = ctl({"--config", "get", "user.default"}, tok, port);
        CHECK(get.rc == 0 && get.out == "wsm\n");
        auto unknown = ctl({"--config", "get", "bogus.key"}, tok, port);
        CHECK(unknown.rc == 1 && has(unknown.err, "bogus.key") && unknown.out.empty());
        auto file_only = ctl({"--config", "get", "interop.allow"}, tok, port);   // review M3: known, file only
        CHECK(file_only.rc == 0 && file_only.out == "xdg-open, code  (file only)\n");
        CHECK(ctl({"--config", "get", "ports.rules"}, tok, port).out == "(file only: see quince.conf)\n");
        auto set = ctl({"--config", "set", "network.localhostForwarding", "false"}, tok, port);
        CHECK(set.rc == 0 && set.out == "applies: next start\n");
        CHECK(config_posts.back() == nlohmann::json({{"key", "network.localhostForwarding"}, {"value", false}}));   // a JSON bool
        auto now = ctl({"--config", "set", "user.default", "admin"}, tok, port);
        CHECK(now.rc == 0 && now.out == "applies: now\n" && config_posts.back().at("value") == "admin");
        auto refused = ctl({"--config", "set", "bogus.key", "1"}, tok, port);
        CHECK(refused.rc == 1 && has(refused.err, "this setting cannot be changed here") && refused.out.empty());
    }
    server.stop();
    {   // H2: wsmacd unreachable
        const auto parsed = wsmac::parse_args({"--install", "--name", "ok-1", "--accept-license"});
        std::ostringstream out, e;
        CHECK(wsmac::run_install(parsed.opt, tok, port, out, e) == 255);
    }

    auto down = ctl({"--status"}, tok, port);
    CHECK(down.rc == 255 && has(down.err, std::to_string(port)));
    auto ver_down = ctl({"--version"}, tok, port);                 // works without the service
    CHECK(ver_down.rc == 0 && has(ver_down.out, "Quince version: 0.3.0-rc.3") && !has(ver_down.out, "quinced"));

    auto help = ctl({"--help"}, {}, port);
    CHECK(help.rc == 0);
    for (const char* verb : {"--status", "--shutdown", "--terminate", "--version", "--path", "--cd", "--exec",
                             "--user", "--ssh-proxy", "--integrate", "--install", "--accept-license",
                             "--enable-file-access", "--disable-file-access", "--quit", "--list", "--usb", "--xcode-install", "--config"})
        CHECK(has(help.out, verb));
    CHECK(has(help.out, "quince") && has(help.out, "'~/dir'") && !has(help.out, "wsmac.exe"));
    CHECK(has(help.out, "Quote guest paths: quince --cd '~/dir' ... (an unquoted ~ is your Linux home)\n"));
    CHECK(has(help.out, "so never pass secrets that way (L-210)\n"));   // FW M-2

    // C1: -g host to guest (the default), -l guest to host; Linux paths only.
    auto pg = ctl({"--path", "/home/u/Quince-share/x"}, {}, port);
    CHECK(pg.rc == 0 && pg.out == "/Volumes/Quince-share/x\n");
    auto pg2 = ctl({"--path", "-g", "/mnt/data/a/b"}, {}, port);
    CHECK(pg2.rc == 0 && pg2.out == "/Volumes/data/a/b\n");
    auto pl = ctl({"--path", "-l", "/Volumes/Quince-share/a/b"}, {}, port);
    CHECK(pl.rc == 0 && pl.out == "/home/u/Quince-share/a/b\n");
    auto pl2 = ctl({"--path", "-l", "~/Linux/data/x"}, {}, port);
    CHECK(pl2.rc == 0 && pl2.out == "/mnt/data/x\n");
    auto pbad = ctl({"--path", "-l", "/etc"}, {}, port);
    CHECK(pbad.rc == 1 && has(pbad.err, "quince --path: /etc: not in a shared folder\n") && pbad.out.empty());
    auto punshared = ctl({"--path", "/home/u/elsewhere"}, {}, port);                         // not under a share
    CHECK(punshared.rc == 1 && has(punshared.err, "not in a shared folder"));
    auto pu8 = ctl({"--path", "/home/u/Quince-share/\xc3\xbc"}, {}, port);
    CHECK(pu8.rc == 0 && pu8.out == "/Volumes/Quince-share/\xc3\xbc\n");

    auto runv = ctl({"uname"}, tok, port);
    CHECK(runv.rc == 1 && has(runv.err, "not implemented"));
    return 0;
}

int main() {
    const int rc = run();
    if (rc == 0) std::cout << "wsmac_cli_control_tests passed\n";
    return rc;
}
