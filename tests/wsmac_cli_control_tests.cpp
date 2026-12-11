// wsmac.exe control verbs (P2 A2) against a real ApiRouter and HttpServer on an ephemeral port:
// --status, --shutdown, --terminate, --version, --path, auth errors and unimplemented verbs.
#include "wsmac/cli.hpp"

#include "wsm/api_listener.hpp"

#include "wsm/api_router.hpp"
#include "wsm/http_server.hpp"
#include "wsm/vm_paths.hpp"

#include <winsock2.h>
#include <windows.h>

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
using Args = std::vector<std::wstring>;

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
    const std::vector<wsm::runtime::Share> shares = {{"C", L"C:\\", wsm::runtime::DriveAccess::ReadWrite},
                                                     {"E", L"E:\\", wsm::runtime::DriveAccess::ReadOnly}};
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
        wchar_t me[32768]{};
        GetModuleFileNameW(nullptr, me, 32768);
        wsm::core::trusted_api_server() = me;
    }
    const std::string tok(64, 'a');
    const uint16_t port = free_port();
    CHECK(port != 0);

    std::mutex mu;
    std::vector<std::string> calls;
    std::atomic<bool> stop_ok{true};
    std::atomic<bool> guest_up{true};
    std::atomic<bool> paused{false};
    auto record = [&](const HttpRequest& r) { std::lock_guard<std::mutex> l(mu); calls.push_back(r.method + " " + r.path); };
    wsm::http::ApiRouter router(tok, port);
    router.add({"GET", "/api/vm/status", [&](const HttpRequest& r, const nlohmann::json&) {
        record(r);
        return json_response(200, {{"state", paused ? "paused" : guest_up ? "running" : "waiting_for_guest"}, {"ssh_port", 53223}, {"instance", "sequoia-t"}, {"guest_connected", guest_up.load()}});
    }});
    // L-228: start on a paused (crashed) runtime is what makes wsmacd restart it.
    router.add({"POST", "/api/vm/start", [&](const HttpRequest& r, const nlohmann::json&) {
        record(r);
        paused = false;
        guest_up = true;
        return json_response(202, {{"job", 7}});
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
    router.add({"POST", "/api/settings/storage/move", [&](const HttpRequest& r, const nlohmann::json&) {
        record(r);
        return json_response(202, {{"job", 7}});
    }});
    router.add({"GET", "/api/jobs", [&](const HttpRequest&, const nlohmann::json&) {
        std::lock_guard<std::mutex> l(mu);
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
    // P3 L1
    router.add({"GET", "/api/instances", [&](const HttpRequest& r, const nlohmann::json&) {
        record(r);
        return json_response(200, {{"default", "wsmac-default"},
            {"instances", {{{"name", "wsmac-default"}, {"state", "running"}, {"macos", "tahoe"}, {"ready", true}},
                           {{"name", "sonoma-2"}, {"state", "stopped"}, {"macos", "sonoma"}, {"ready", false}}}}});
    }});
    router.add({"GET", "/api/versions", [&](const HttpRequest& r, const nlohmann::json&) {
        record(r);
        return json_response(200, {{"online", false},
            {"versions", {{{"slug", "tahoe"}, {"name", "macOS Tahoe"}, {"supported", true}},
                          {{"slug", "sonoma"}, {"name", "macOS Sonoma"}, {"supported", false}}}}});
    }});
    // H11-2
    router.add({"GET", "/api/usb/devices", [&](const HttpRequest& r, const nlohmann::json&) {
        record(r);
        return json_response(200, {{"ok", true},
            {"devices", {{{"bus", 1}, {"address", 9}, {"product", 0x1001}, {"vendor", 0x303A}, {"kind", "serial"}, {"port", "4"}, {"attached", true}},
                         {{"bus", 2}, {"address", 3}, {"product", 0x12A8}, {"vendor", 0x05AC}, {"kind", "apple"}, {"port", ""}, {"attached", false}}}}});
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
    for (const char* path : {"/api/keychain/import", "/api/keychain/unlock", "/api/instances/snapshot"})
        router.add({"POST", path, [&](const HttpRequest& r, const nlohmann::json& j) {
            record(r);
            last_body = j.dump();
            return json_response(202, {{"job", 7}});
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
    wsm::http::HttpServer server(router);
    std::string err;
    CHECK(server.listen(port, err));
    server.start();

    auto st = ctl({L"--status"}, tok, port);
    CHECK(st.rc == 0 && has(st.out, "running") && has(st.out, "53223"));
    CHECK(has(st.out, "Forwarded ports: 3000, 5173"));
    auto bad = ctl({L"--status"}, std::string(64, 'b'), port);
    CHECK(bad.rc == 1 && has(bad.err, "token"));

    auto sd = ctl({L"--shutdown"}, tok, port);
    CHECK(sd.rc == 0 && calls.back() == "POST /api/vm/stop");
    stop_ok = false;
    auto sdf = ctl({L"--shutdown"}, tok, port);
    CHECK(sdf.rc == 1 && has(sdf.err, "x-stop-failed"));
    auto tm = ctl({L"--terminate"}, tok, port);
    CHECK(tm.rc == 0 && calls.back() == "POST /api/vm/terminate");

    // L-219: /api/vm/start's job ends when QEMU runs; a session waits until the guest's SSH is up.
    CHECK(wsmac::wait_for_guest(tok, port, 3000));
    // V2 T2: the session then uses the instance wsmacd runs (its port and key), not wsmac-default.
    CHECK(wsm::runtime::active_instance("C:\nonexistent-root") == "sequoia-t");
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
        CHECK(has(perr.str(), "tahoe-2") && has(perr.str(), "sequoia-t") && has(perr.str(), "wsmac --set-default tahoe-2"));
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
    std::thread later([&] { Sleep(700); guest_up = true; });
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
        { wsmac::Heartbeat hb(tok, port); Sleep(300); }
        CHECK(calls.size() == before + 1 && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(3));
    }
    {   // L2: a wsmacd that accepts but never answers holds one heartbeat for about 2 s at most.
        SOCKET silent = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        bind(silent, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        listen(silent, 4);
        int len = sizeof(addr);
        getsockname(silent, reinterpret_cast<sockaddr*>(&addr), &len);
        const auto t0 = std::chrono::steady_clock::now();
        const bool beat = wsmac::heartbeat_once(tok, ntohs(addr.sin_port));
        const auto took = std::chrono::steady_clock::now() - t0;
        closesocket(silent);
        CHECK(!beat && took < std::chrono::milliseconds(3000));
    }

    {   // P3 L1
        auto lv = ctl({L"-l", L"-v"}, tok, port);
        CHECK(lv.rc == 0 && has(lv.out, "  NAME            STATE      MACOS\n"));
        CHECK(has(lv.out, "* wsmac-default   Running    tahoe\n") && has(lv.out, "  sonoma-2        Stopped    sonoma\n"));
        auto l = ctl({L"-l"}, tok, port);
        CHECK(l.rc == 0 && has(l.out, "* wsmac-default\n") && has(l.out, "  sonoma-2\n") && !has(l.out, "Running"));
        auto on = ctl({L"--list", L"--online"}, tok, port);
        CHECK(on.rc == 0 && has(on.out, "tahoe") && has(on.out, "macOS Sonoma") && has(on.out, "not supported yet"));
        auto usb = ctl({L"--list", L"--usb"}, tok, port);   // H11-2
        CHECK(usb.rc == 0 && has(usb.out, "  ID         KIND       WHERE        STATE\n"));
        CHECK(has(usb.out, "  303a:1001  serial     1:port 4     attached\n") && has(usb.out, "  05ac:12a8  apple      2:addr 3     -\n"));
        auto sd = ctl({L"--set-default", L"sonoma-2"}, tok, port);
        CHECK(sd.rc == 0 && default_body == R"({"name":"sonoma-2"})");
        auto nope = ctl({L"--set-default", L"nope"}, tok, port);
        CHECK(nope.rc == 1 && has(nope.err, "No instance named nope."));
    }

    {   // P3 H2: wsmac --install drives /api/setup/begin and /api/setup/progress.
        auto install = [&](const Args& a, bool cancel_now = false) {
            const auto parsed = wsmac::parse_args(a);
            std::ostringstream out, err;
            std::atomic<bool> cancelled{cancel_now};
            const int rc = wsmac::run_install(parsed.opt, tok, port, out, err, &cancelled, std::chrono::milliseconds(20));
            return Out{rc, out.str(), err.str()};
        };
        const auto before = calls.size();
        auto nolic = install({L"--install", L"--name", L"ok-1"});
        CHECK(nolic.rc == 3 && calls.size() == before && has(nolic.err, "https://www.apple.com/legal/sla/") &&
              has(nolic.err, "--accept-license"));
        auto unnamed = install({L"--install", L"--accept-license"});   // the fake lists two instances already
        CHECK(unnamed.rc == 2 && has(unnamed.err, "--name"));
        auto installed = install({L"--install", L"--name", L"wsmac-default", L"--accept-license"});
        CHECK(installed.rc == 2 && has(installed.err, "already installed"));
        auto ventura = install({L"--install", L"--version", L"ventura", L"--name", L"v-1", L"--accept-license"});
        CHECK(ventura.rc == 4 && has(ventura.err, "Unknown or unsupported macOS version: ventura."));
        auto busy = install({L"--install", L"--name", L"busy-1", L"--accept-license"});
        CHECK(busy.rc == 5 && has(busy.err, "only one macOS runs at a time"));
        auto ok = install({L"--install", L"--name", L"ok-1", L"--accept-license"});
        CHECK(ok.rc == 0 && ok.out == "[ 10%] Downloading macOS from Apple: About 19.7 GB\n[100%] macOS is ready\n");
        {   // L-308: each progress line is flushed (redirected stdout showed none for 30 min).
            FlushCount buf;
            std::ostream out(&buf);
            std::ostringstream e;
            std::atomic<bool> no{false};
            const auto parsed = wsmac::parse_args({L"--install", L"--name", L"ok-1", L"--accept-license"});
            CHECK(wsmac::run_install(parsed.opt, tok, port, out, e, &no, std::chrono::milliseconds(20)) == 0);
            CHECK(buf.syncs >= 2);
        }
        const auto body = nlohmann::json::parse(begin_body);
        CHECK(body.at("license_accepted") == true && body.at("via") == "wsmac --install --accept-license");
        CHECK(body.at("macos") == "tahoe" && body.at("instance") == "ok-1");
        CHECK(!body.contains("allow_unsupported"));
        auto t2 = install({L"--install", L"--version", L"sequoia", L"--name", L"ok-1", L"--allow-unsupported", L"--accept-license"});
        CHECK(t2.rc == 0);
        const auto t2_body = nlohmann::json::parse(begin_body);
        CHECK(t2_body.at("macos") == "sequoia" && t2_body.at("allow_unsupported") == true);
        auto failed = install({L"--install", L"--name", L"fail-1", L"--accept-license"});
        CHECK(failed.rc == 1 && has(failed.err, "x-setup-failed"));
        {   // P4 D2: --install --devtools posts the developer tools job only after setup is ready.
            { std::lock_guard<std::mutex> l(mu); job_result = {{"ok", true}, {"clt", "26.1"}, {"port", "2.12.7"}}; }
            const auto at = calls.size();
            auto dt = install({L"--install", L"--name", L"ok-1", L"--accept-license", L"--devtools"});
            CHECK(dt.rc == 0 && has(dt.out, "macOS is ready\n") && has(dt.out, "Command Line Tools 26.1 and MacPorts 2.12.7 are installed."));
            const std::vector<std::string> seen(calls.begin() + static_cast<std::ptrdiff_t>(at), calls.end());
            const auto begin = std::find(seen.begin(), seen.end(), "POST /api/setup/begin");
            const auto tools = std::find(seen.begin(), seen.end(), "POST /api/devtools/install");
            CHECK(begin != seen.end() && tools != seen.end() && begin < tools);
            const auto at_fail = calls.size();
            auto nodt = install({L"--install", L"--name", L"fail-1", L"--accept-license", L"--devtools"});
            CHECK(nodt.rc == 1 && std::count(calls.begin() + static_cast<std::ptrdiff_t>(at_fail), calls.end(),
                                             std::string("POST /api/devtools/install")) == 0);
            { std::lock_guard<std::mutex> l(mu); job_result = {{"ok", false}, {"error", "MacPorts' installer has the wrong SHA-256 (00)."}}; }
            auto bad = ctl({L"--devtools", L"--accept-license"}, tok, port);
            CHECK(bad.rc == 1 && has(bad.err, "wrong SHA-256"));
            // L-405: wsmac waits longer than wsmacd's 3-hour devtools limit, so the job's own error is shown.
            static_assert(wsmac::kDevtoolsWaitMs > 3u * 60 * 60 * 1000);
            { std::lock_guard<std::mutex> l(mu); job_result = nullptr; }
        }
        {   // P4 X1: --xcode-install sends the consent and the iOS platform, prints each stage once.
            const auto dir = std::filesystem::temp_directory_path() / ("wsmac-xcode-" + std::to_string(GetCurrentProcessId()));
            std::filesystem::create_directories(dir);
            std::ofstream(dir / "Xcode_26.6_Universal.xip") << "x";
            std::ofstream(dir / "fail.xip") << "x";
            const auto xcode = [&](const std::wstring& file) {
                const auto parsed = wsmac::parse_args({L"--xcode-install", (dir / file).wstring(), L"--accept-license"});
                std::ostringstream out, err;
                const int rc = wsmac::run_xcode_install(parsed.opt, tok, port, out, err, std::chrono::milliseconds(5));
                return Out{rc, out.str(), err.str()};
            };
            auto ok = xcode(L"Xcode_26.6_Universal.xip");
            const auto xb = nlohmann::json::parse(xcode_body);
            CHECK(ok.rc == 0 && ok.out == "Copying Xcode.xip\nUnpacking Xcode\nXcode is installed.\n");
            CHECK(xb.at("accept_license") == true && xb.at("ios_platform") == true && xb.at("open_after") == false &&
                  has(xb.at("path").get<std::string>(), "Xcode_26.6_Universal.xip"));
            auto bad = xcode(L"fail.xip");
            CHECK(bad.rc == 1 && has(bad.err, "only for Apple silicon"));
            auto missing = xcode(L"none.xip");
            CHECK(missing.rc == 1 && has(missing.err, "was not found"));
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
        }
        {   // P4 K1: the import posts the file and the password (from main, never argv).
            { std::lock_guard<std::mutex> l(mu); job_result = {{"ok", true}, {"result", "identity WSMac Test Signing"}}; }
            auto parsed = wsmac::parse_args({L"--keychain-import", L"C:\\certs\\dev.p12"});
            parsed.opt.password = "p12-secret";
            std::ostringstream out, err;
            CHECK(wsmac::run_control(parsed.opt, tok, port, out, err) == 0 && out.str() == "Imported identity WSMac Test Signing.\n");
            const auto kb = nlohmann::json::parse(last_body);
            CHECK(kb.at("file") == "C:\\certs\\dev.p12" && kb.at("password") == "p12-secret");
            { std::lock_guard<std::mutex> l(mu); job_result = {{"ok", true}, {"result", "unlocked"}}; }
            auto unlock = ctl({L"--keychain-unlock"}, tok, port);
            CHECK(unlock.rc == 0 && unlock.out == "The login keychain is unlocked.\n");
            // P4 V1
            auto list = ctl({L"--snapshot", L"wsmac-default"}, tok, port);
            CHECK(list.rc == 0 && list.out == "clean\nxcode\n" && calls.back() == "GET /api/instances/snapshots");
            { std::lock_guard<std::mutex> l(mu); job_result = {{"ok", true}}; }
            auto take = ctl({L"--restore", L"wsmac-default", L"clean"}, tok, port);
            CHECK(take.rc == 0 && nlohmann::json::parse(last_body) ==
                  nlohmann::json({{"name", "wsmac-default"}, {"snapshot", "clean"}, {"action", "restore"}}));
            { std::lock_guard<std::mutex> l(mu); job_result = {{"ok", false}, {"error", "Stop wsmac-default first."}}; }
            auto refused = ctl({L"--snapshot", L"wsmac-default", L"clean"}, tok, port);
            CHECK(refused.rc == 1 && has(refused.err, "Stop wsmac-default first.") &&
                  nlohmann::json::parse(last_body).at("action") == "create");
            { std::lock_guard<std::mutex> l(mu); job_result = nullptr; }
            // P5 Q1: waits for this install's wsmacd to exit; a deadline ends the wait.
            int probes = 0;
            std::ostringstream qo, qe;
            CHECK(wsmac::run_quit(tok, port, qo, qe, [&] { return ++probes < 3; }, std::chrono::milliseconds(5000)) == 0 &&
                  calls.back() == "POST /api/quit" && has(qo.str(), "WSMac has quit."));
            std::ostringstream so, se;
            CHECK(wsmac::run_quit(tok, port, so, se, [] { return true; }, std::chrono::milliseconds(50)) == 1 &&
                  has(se.str(), "still running"));
        }
        auto cancel = install({L"--install", L"--name", L"cancel-1", L"--accept-license"}, true);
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
        CHECK(wsmac::parse_args({L"--enable-file-access"}).opt.verb == wsmac::Verb::FileAccess);
        CHECK(!wsmac::parse_args({L"--disable-file-access"}).opt.file_access_on);
        CHECK(!wsmac::parse_args({L"--enable-file-access", L"-u", L"x"}).error.empty());
        // Already on: nothing is opened.
        auto already = fa({L"--enable-file-access"}, {"on"});
        CHECK(already.rc == 0 && fa_opens == 0 && has(already.out, "Full Disk Access for remote logins): on"));
        // off, off, then on: the pane opens once, the steps and the risk are printed, exit 0.
        auto turned = fa({L"--enable-file-access"}, {"off", "off", "on"});
        CHECK(turned.rc == 0 && fa_opens == 1);
        CHECK(has(turned.out, "Privacy & Security > Full Disk Access") && has(turned.out, "/usr/libexec/sshd-keygen-wrapper") &&
              has(turned.out, "If your macOS shows \"Allow full disk access for remote users\"") && has(turned.out, "read all of its files"));
        CHECK(has(turned.out, "File access for wsmac: on\n"));
        // Never changed within the wait: exit 1 and say so.
        auto waited = fa({L"--enable-file-access"}, {"off"}, 3);
        CHECK(waited.rc == 1 && fa_opens == 2 && has(waited.out, "still off"));
        // Disable: the same flow, the other way.
        auto off = fa({L"--disable-file-access"}, {"on", "off"});
        CHECK(off.rc == 0 && fa_opens == 3 && has(off.out, "Privacy & Security > Full Disk Access, turn off sshd-keygen-wrapper") && !has(off.out, "read all of its files"));
    }

    {   // L-321: a move on the same drive renames and leaves no old copy, so --delete-old is not offered.
        { std::lock_guard<std::mutex> l(mu); job_result = {{"ok", true}, {"path", "H:\\New\\WSMac-Runtime"}, {"same_volume", true}}; }
        auto same = ctl({L"--move-storage", L"H:\\New"}, tok, port);
        CHECK(same.rc == 0 && has(same.out, "The storage is now in H:\\New\\WSMac-Runtime.") && !has(same.out, "--delete-old"));
        { std::lock_guard<std::mutex> l(mu); job_result = {{"ok", true}, {"path", "D:\\New\\WSMac-Runtime"}, {"same_volume", false}}; }
        auto copy = ctl({L"--move-storage", L"D:\\New"}, tok, port);
        CHECK(copy.rc == 0 && has(copy.out, "wsmac --move-storage --delete-old"));
        { std::lock_guard<std::mutex> l(mu); job_result = nullptr; }
    }

    auto ver = ctl({L"--version"}, tok, port);
    CHECK(ver.rc == 0 && has(ver.out, "WSMac version: 0.1.0") && has(ver.out, "wsmacd: 9.8.7"));
    server.stop();
    {   // H2: wsmacd unreachable
        const auto parsed = wsmac::parse_args({L"--install", L"--name", L"ok-1", L"--accept-license"});
        std::ostringstream out, e;
        CHECK(wsmac::run_install(parsed.opt, tok, port, out, e) == 255);
    }

    auto down = ctl({L"--status"}, tok, port);
    CHECK(down.rc == 1 && has(down.err, std::to_string(port)));
    auto ver_down = ctl({L"--version"}, tok, port);                 // works without the service
    CHECK(ver_down.rc == 0 && has(ver_down.out, "WSMac version: 0.1.0") && !has(ver_down.out, "wsmacd"));

    auto help = ctl({L"--help"}, {}, port);
    CHECK(help.rc == 0);
    for (const char* verb : {"--status", "--shutdown", "--terminate", "--version", "--path", "--cd", "--exec",
                             "--user", "--ssh-proxy", "--integrate", "--install", "--accept-license",
                             "--enable-file-access", "--disable-file-access"})
        CHECK(has(help.out, verb));

    auto pu = ctl({L"--path", L"C:\\Users\\x"}, {}, port);
    CHECK(pu.rc == 0 && pu.out == "/Volumes/C/Users/x\n");
    auto pw = ctl({L"--path", L"-w", L"/Volumes/C/a/b"}, {}, port);
    CHECK(pw.rc == 0 && pw.out == "C:\\a\\b\n");
    auto pm = ctl({L"--path", L"-m", L"~/Windows/E/x"}, {}, port);
    CHECK(pm.rc == 0 && pm.out == "E:/x\n");
    auto pbad = ctl({L"--path", L"-w", L"/etc"}, {}, port);
    CHECK(pbad.rc == 1 && has(pbad.err, "/etc is not shared with macOS; add it in WSMac Settings > Sharing") && pbad.out.empty());
    auto punshared = ctl({L"--path", L"F:\\x"}, {}, port);                                   // F: is not shared
    CHECK(punshared.rc == 1 && has(punshared.err, "is not shared with macOS"));
    auto pu8 = ctl({L"--path", L"C:\\\u00fc"}, {}, port);
    CHECK(pu8.rc == 0 && pu8.out == "/Volumes/C/\xc3\xbc\n");

    auto runv = ctl({L"uname"}, tok, port);
    CHECK(runv.rc == 1 && has(runv.err, "not implemented"));
    return 0;
}

int main() {
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;
    const int rc = run();
    WSACleanup();
    if (rc == 0) std::cout << "wsmac_cli_control_tests passed\n";
    return rc;
}
