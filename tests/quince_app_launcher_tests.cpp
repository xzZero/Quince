// quince-launch (P3 L4): argument parsing, the launch body, GVariant quoting, the notify argv, and
// run_launcher against an in-process quinced fake. Notifications go through an injected runner:
// no gdbus runs and no desktop notification is ever shown.
#include "wsm/app_launcher.hpp"

#include "wsm/api_listener.hpp"
#include "wsm/api_router.hpp"
#include "wsm/http_server.hpp"

#include <unistd.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>

#define CHECK(cond) do { \
    if (!(cond)) { std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; return 1; } \
} while (0)

using namespace wsm::runtime;
using wsm::http::HttpRequest;
using wsm::http::json_response;
namespace fs = std::filesystem;

namespace {

std::variant<LaunchArgs, std::string> parse(std::vector<std::string> a) {
    std::vector<char*> v;
    for (auto& s : a) v.push_back(s.data());
    v.push_back(nullptr);
    return parse_launch_args(static_cast<int>(a.size()), v.data());
}
const LaunchArgs* ok(const std::variant<LaunchArgs, std::string>& r) { return std::get_if<LaunchArgs>(&r); }

} // namespace

static int run() {
    // parse_launch_args
    {
        const auto r = parse({"quince-launch", "com.apple.TextEdit", "file:///home/u/a%20b.txt", "/x/y"});
        CHECK(ok(r) && ok(r)->mode == LaunchArgs::Open && ok(r)->bundle == "com.apple.TextEdit");
        CHECK((ok(r)->files == std::vector<std::string>{"/home/u/a b.txt", "/x/y"}));
        CHECK(ok(parse({"quince-launch", "--", "com.apple.TextEdit"})));   // strict argv: -- before the id
        const auto rel = parse({"quince-launch", "com.apple.TextEdit", "rel.txt"});
        CHECK(ok(rel) && ok(rel)->files[0] == (fs::current_path() / "rel.txt").string());
        CHECK(!ok(parse({"quince-launch", "../x"})));
        CHECK(!ok(parse({"quince-launch", "-x"})));
        CHECK(!ok(parse({"quince-launch", "--", "-x"})));
        CHECK(!ok(parse({"quince-launch"})));
        CHECK(!ok(parse({"quince-launch", "--install"})));
        CHECK(!ok(parse({"quince-launch", "com.apple.TextEdit", "http://x"})));
        CHECK(!ok(parse({"quince-launch", "com.apple.TextEdit", "file://otherhost/x"})));
        std::vector<std::string> many = {"quince-launch", "com.apple.TextEdit"};
        for (int i = 0; i < 32; ++i) many.push_back("/f" + std::to_string(i));
        CHECK(ok(parse(many)));
        many.push_back("/one-more");
        CHECK(!ok(parse(many)));
        const auto inst = parse({"quince-launch", "--install", "/a/b.dmg"});
        CHECK(ok(inst) && ok(inst)->mode == LaunchArgs::Install && ok(inst)->bundle == "/a/b.dmg");
        const auto bg = parse({"quince-launch", "--background"});
        CHECK(ok(bg) && ok(bg)->mode == LaunchArgs::Background);
    }
    // open_args_mapped
    {
        ::setenv("QUINCE_TEST_ACT", "abc", 1);
        LaunchArgs a; a.bundle = "com.apple.TextEdit"; a.files = {"/x/y"};
        const auto b = launch_body(a, "QUINCE_TEST_ACT");
        CHECK(b == (nlohmann::json{{"id", "com.apple.TextEdit"}, {"files", {"/x/y"}}, {"activation_token", "abc"}}));
        ::unsetenv("QUINCE_TEST_ACT");
        CHECK(!launch_body(a, "QUINCE_TEST_ACT").contains("activation_token"));
    }
    // gvariant_quote, notify_argv
    {
        CHECK(gvariant_quote("it's \\ \n ok") == "'it\\'s \\\\  ok'");
        CHECK(gvariant_quote(std::string("a\0b\x1f", 4)) == "'ab'");
        CHECK(gvariant_quote(std::string(5000, 'x')).size() <= 1024);
        CHECK(gvariant_quote(std::string(1000, '\'')).size() <= 1024);
        CHECK(gvariant_quote("caf\xc3\xa9") == "'caf\xc3\xa9'");
        CHECK(gvariant_quote("bad\xff") == "'bad'");
        const auto n = notify_argv("S", "B", 7);
        CHECK(n.size() == 17);
        CHECK(n[0] == "/usr/bin/gdbus" && n[9] == "'Quince'" && n[10] == "7" && n[11] == "'quince'" && n[12] == "'S'" && n[13] == "'B'" &&
              n[14] == "[]" && n[15] == "{}" && n[16] == "5000");
    }

    // run_launcher against a fake quinced
    wsm::core::trusted_api_server() = fs::read_symlink("/proc/self/exe");
    const std::string tok(64, 'a');
    std::mutex mu;
    std::vector<std::string> posts;
    std::vector<nlohmann::json> bodies;
    nlohmann::json launch_reply = {{"ok", true}};
    int launch_status = 200;
    std::atomic<int> job_polls{0}, status_polls{0};
    wsm::http::ApiRouter probe("x", 0);
    wsm::http::HttpServer ps(probe);
    std::string err;
    CHECK(ps.listen(0, err));
    const uint16_t port = ps.port();
    ps.stop();
    wsm::http::ApiRouter router(tok, port);
    router.add({"POST", "/api/apps/launch", [&](const HttpRequest& r, const nlohmann::json& j) {
        std::lock_guard<std::mutex> l(mu); posts.push_back(r.path); bodies.push_back(j);
        return json_response(launch_status, launch_reply);
    }});
    router.add({"GET", "/api/jobs", [&](const HttpRequest&, const nlohmann::json&) {
        if (job_polls++ < 1) return json_response(200, {{"id", 5}, {"state", "running"}});
        return json_response(200, {{"id", 5}, {"state", "done"}, {"result", {{"ok", true}}}});
    }});
    router.add({"POST", "/api/apps/install", [&](const HttpRequest& r, const nlohmann::json& j) {
        std::lock_guard<std::mutex> l(mu); posts.push_back(r.path); bodies.push_back(j);
        return json_response(200, {{"ok", true}, {"job", 1}});
    }});
    router.add({"GET", "/api/apps/install/status", [&](const HttpRequest&, const nlohmann::json&) {
        const bool done = status_polls++ >= 1;
        return json_response(200, {{"done", done}, {"ok", true}, {"percent", done ? 100 : 40}, {"stage", "Copying"}, {"error", ""}});
    }});
    wsm::http::HttpServer server(router);
    CHECK(server.listen(port, err));
    server.start();

    std::vector<std::vector<std::string>> notes;
    LauncherDeps d;
    d.port = port;
    d.exe_dir = "/";
    d.ensure = [](const fs::path&, uint16_t) { return std::string(); };
    d.token = [&] { return tok; };
    d.notify = [&](const std::vector<std::string>& a) { std::lock_guard<std::mutex> l(mu); notes.push_back(a); return 41u; };
    d.slow = std::chrono::milliseconds(2000);
    d.poll = std::chrono::milliseconds(10);

    LaunchArgs open; open.bundle = "com.apple.TextEdit";
    CHECK(run_launcher(open, d) == 0);
    CHECK(posts.size() == 1 && posts[0] == "/api/apps/launch" && bodies[0]["id"] == "com.apple.TextEdit");
    CHECK(notes.empty());

    posts.clear(); bodies.clear();
    launch_reply = {{"ok", false}, {"error", "x'y"}};
    launch_status = 404;
    CHECK(run_launcher(open, d) == 1);
    CHECK(posts.size() == 1 && notes.size() == 1);
    CHECK(notes[0].size() == 17 && notes[0][13] == "'x\\'y'");

    // A slow launch (a job): "Starting macOS" shows, the result replaces it (same id).
    notes.clear();
    launch_reply = {{"job", 5}}; launch_status = 202;
    d.slow = std::chrono::milliseconds(0);
    CHECK(run_launcher(open, d) == 0);
    CHECK(notes.size() == 2 && notes[0][10] == "0" && notes[1][10] == "41");
    CHECK(notes[0][12].find("Starting macOS") != std::string::npos);

    // The service does not come up: a notification and rc 1, no request.
    notes.clear(); posts.clear();
    auto bad = d;
    bad.ensure = [](const fs::path&, uint16_t) { return std::string("no quinced"); };
    CHECK(run_launcher(open, bad) == 1 && posts.empty() && notes.size() == 1 && notes[0][13] == "'no quinced'");

    // --background: the service only.
    LaunchArgs bg; bg.mode = LaunchArgs::Background;
    CHECK(run_launcher(bg, d) == 0 && posts.empty());

    // --install: kinds come from install_kind_of; a file the list does not know is rc 2 with no request.
    const fs::path dir = fs::path(std::getenv("TMPDIR") ? std::getenv("TMPDIR") : ".") / ("quince-launch-test-" + std::to_string(getpid()));
    fs::create_directories(dir);
    for (const char* n : {"a.exe", "x.tgz", "X.xip"}) std::ofstream(dir / n) << "x";
    notes.clear(); posts.clear(); bodies.clear();
    LaunchArgs in; in.mode = LaunchArgs::Install;
    in.bundle = (dir / "a.exe").string();
    CHECK(run_launcher(in, d) == 2 && posts.empty());
    for (const char* n : {"x.tgz", "X.xip"}) {
        status_polls = 0; posts.clear(); bodies.clear(); notes.clear();
        in.bundle = (dir / n).string();
        CHECK(run_launcher(in, d) == 0);
        CHECK(posts.size() == 1 && posts[0] == "/api/apps/install");
        CHECK(bodies[0]["path"] == in.bundle && bodies[0]["chosen_by_user"] == true);
        CHECK(notes.size() >= 2 && notes.back()[12].find("installed") != std::string::npos);
        CHECK(notes[1][10] == "41");   // replaces the first
    }
    in.bundle = (dir / "missing.dmg").string();
    CHECK(run_launcher(in, d) == 2);
    server.stop();
    fs::remove_all(dir);
    return 0;
}

int main() {
    try { return run(); } catch (const std::exception& e) { std::cerr << "exception: " << e.what() << "\n"; return 1; }
}
