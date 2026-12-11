// The interop (P2) route group's checks, moved unchanged from wsmac_wsmd_routes_tests.cpp by P1 A5a (its routes
// moved to src/wsm-runtime/src/wsmd_routes_interop.cpp). Not built: in QUINCE_TESTS_NOT_PORTED until
// P2 builds the group. The blocks ran inside that file's run(): they use its fixture (root_path,
// root, router, ctx, H, json_ct, text_ct, host, token, runtime, provisioner, installer, jobs,
// req, with); P2 gives this file the same fixture, on WsmdContext as it is then.
// Their Windows values (USERPROFILE, GetCurrentProcessId, Sleep, C:\ paths) are ported with them.
#include "wsm/api_router.hpp"
#include "wsm/wsmd_routes.hpp"
#include "wsm/interop.hpp"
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

static int run_interop_checks(/* the run() fixture of wsmac_wsmd_routes_tests.cpp */) {
    namespace fs = std::filesystem;
    {   // P2 D1: guest interop. Only the guest token, also from 10.0.2.2; nothing is started here.
        const std::string ghost = "10.0.2.2:" + std::to_string(wsm::product::kApiPort);
        const Headers G = {{"host", ghost}, {"authorization", "Bearer " + interop_token}, {"content-type", "application/json"}};
        const std::string cmd = R"({"cwd":"L3RtcA==","argv":["Y21kLmV4ZQ==","L2M=","Y2FsYw=="]})";   // cmd.exe /c calc
        const auto profile = root_path / "profile";
        fs::create_directories(profile);
        _putenv_s("USERPROFILE", profile.string().c_str());   // no .wsmacconfig: interop on
        auto rejected = router.dispatch(req("POST", "/api/interop/exec", G, cmd));
        CHECK(rejected.status == 400 && nlohmann::json::parse(rejected.body)["error"].get<std::string>().find("not an allowed") != std::string::npos);
        CHECK(router.dispatch(req("POST", "/api/interop/exec", G, R"({"cwd":"!","argv":[]})")).status == 400);
        CHECK(router.dispatch(req("POST", "/api/interop/exec", with(G, {{"authorization", "Bearer " + token}}), cmd)).status == 401);   // API token
        CHECK(router.dispatch(req("POST", "/api/interop/exec", with(G, {{"origin", "http://" + ghost}}), cmd)).status == 403);
        CHECK(router.dispatch(req("POST", "/api/interop/exec", with(G, {{"host", "evil.example:17521"}}), cmd)).status == 403);
        CHECK(router.dispatch(req("GET", "/api/vm/status", with(H, {{"authorization", "Bearer " + interop_token}}))).status == 401);
        CHECK(router.dispatch(req("GET", "/api/vm/status", with(H, {{"host", ghost}}))).status == 403);
        std::ofstream(profile / ".wsmacconfig") << "[interop]\nenabled = false\n";
        CHECK(router.dispatch(req("POST", "/api/interop/exec", G, cmd)).status == 403);

        // P4 E3: Git credential sharing. A fake runner stands in for Git for Windows; no real git,
        // no real credential. -2 = Git for Windows is not installed.
        int git_rc = -2;
        std::string git_verb, git_input;
        std::atomic<bool> git_hold{false}, git_entered{false};
        ctx.git_credential = [&](const char* verb, const std::string& input, std::string& output) {
            // L1: the first call while git_hold stands in for git waiting on a Git Credential Manager window.
            if (git_hold && !git_entered.exchange(true))
                while (git_hold) Sleep(5);
            git_verb = verb;
            git_input = input;
            output = "protocol=https\nhost=github.com\nusername=fake\npassword=fake-pass\n";
            return git_rc;
        };
        const std::string get = R"({"op":"get","input":"cHJvdG9jb2w9aHR0cHMKaG9zdD1naXRodWIuY29tCg=="})";   // protocol=https host=github.com
        std::ofstream(profile / ".wsmacconfig", std::ios::trunc) << "";   // the default: off
        auto off = router.dispatch(req("POST", "/api/interop/git-credential", G, get));
        CHECK(off.status == 403 && nlohmann::json::parse(off.body)["error"] ==
              "Git credential sharing is off. Set [interop] gitCredentials=true in .wsmacconfig.");
        std::ofstream(profile / ".wsmacconfig", std::ios::trunc) << "[interop]\nenabled = false\ngitCredentials = true\n";
        CHECK(router.dispatch(req("POST", "/api/interop/git-credential", G, get)).status == 403);
        // Security review M1: on, but no host listed: nothing is shared, and git never runs.
        std::ofstream(profile / ".wsmacconfig", std::ios::trunc) << "[interop]\ngitCredentials = true\n";
        auto unlisted = router.dispatch(req("POST", "/api/interop/git-credential", G, get));
        CHECK(unlisted.status == 403 && nlohmann::json::parse(unlisted.body)["error"] ==
              "github.com is not in [interop] gitCredentialHosts in .wsmacconfig.");
        std::ofstream(profile / ".wsmacconfig", std::ios::trunc) << "[interop]\ngitCredentials = true\ngitCredentialHosts = gitlab.com\n";
        CHECK(router.dispatch(req("POST", "/api/interop/git-credential", G, get)).status == 403);
        const std::string store = R"({"op":"store","input":"cHJvdG9jb2w9aHR0cHMKaG9zdD1naXRodWIuY29tCnVzZXJuYW1lPXUKcGFzc3dvcmQ9cAo="})";
        const std::string erase = R"({"op":"erase","input":"cHJvdG9jb2w9aHR0cHMKaG9zdD1naXRodWIuY29tCnVzZXJuYW1lPXUKcGFzc3dvcmQ9cAo="})";
        CHECK(router.dispatch(req("POST", "/api/interop/git-credential", G, store)).status == 403);   // github.com, u, p
        CHECK(router.dispatch(req("POST", "/api/interop/git-credential", G, erase)).status == 403);
        CHECK(git_verb.empty());
        std::ofstream(profile / ".wsmacconfig", std::ios::trunc) << "[interop]\ngitCredentials = true\ngitCredentialHosts = gitlab.com, GitHub.com\n";
        CHECK(router.dispatch(req("POST", "/api/interop/git-credential", with(G, {{"authorization", "Bearer " + token}}), get)).status == 401);
        CHECK(router.dispatch(req("POST", "/api/interop/git-credential", with(G, {{"origin", "http://" + ghost}}), get)).status == 403);
        CHECK(git_verb.empty());   // nothing ran yet
        auto missing = router.dispatch(req("POST", "/api/interop/git-credential", G, get));
        CHECK(missing.status == 404 && nlohmann::json::parse(missing.body)["error"] == "Git for Windows is not installed.");
        git_rc = 0;
        auto got = router.dispatch(req("POST", "/api/interop/git-credential", G, get));
        CHECK(got.status == 200 && git_verb == "fill" && git_input == "protocol=https\nhost=github.com\n");
        const auto reply = nlohmann::json::parse(got.body);
        CHECK(reply["ok"] == true && wsm::runtime::decode_interop_base64(reply["output"]) ==
              std::optional<std::string>("username=fake\npassword=fake-pass\n"));   // M1: the credential fields only
        CHECK(router.dispatch(req("POST", "/api/interop/git-credential", G, store)).status == 200 && git_verb == "approve");
        CHECK(router.dispatch(req("POST", "/api/interop/git-credential", G, erase)).status == 200 && git_verb == "reject");
        {   // Security review L1: one git call at a time; another request meanwhile gets 429 at once.
            git_hold = true;
            int first = 0;
            std::thread waiting([&] { first = router.dispatch(req("POST", "/api/interop/git-credential", G, get)).status; });
            while (!git_entered) Sleep(5);
            auto busy = router.dispatch(req("POST", "/api/interop/git-credential", G, get));
            git_hold = false;
            waiting.join();
            CHECK(busy.status == 429 && first == 200);
            CHECK(router.dispatch(req("POST", "/api/interop/git-credential", G, get)).status == 200);   // free again
        }
        git_verb.clear();
        CHECK(router.dispatch(req("POST", "/api/interop/git-credential", G, R"({"op":"fill","input":""})")).status == 400);
        CHECK(router.dispatch(req("POST", "/api/interop/git-credential", G, R"({"op":"get","input":"!"})")).status == 400);
        CHECK(router.dispatch(req("POST", "/api/interop/git-credential", G,   // protocol=http host=github.com
              R"({"op":"get","input":"cHJvdG9jb2w9aHR0cApob3N0PWdpdGh1Yi5jb20K"})")).status == 400);
        CHECK(git_verb.empty());   // refused input never reaches git
        git_rc = 128;   // git found no credential
        auto none = router.dispatch(req("POST", "/api/interop/git-credential", G, get));
        CHECK(none.status == 502 && none.body.find("fake-pass") == std::string::npos);
        // The log line has the op, the host and the exit code; never the credential.
        std::ifstream log_in(root_path / "logs" / "runtime.log", std::ios::binary);
        const std::string log((std::istreambuf_iterator<char>(log_in)), std::istreambuf_iterator<char>());
        CHECK(log.find("git credential get github.com -> 0") != std::string::npos);
        CHECK(log.find("git credential get github.com refused: not in gitCredentialHosts") != std::string::npos);
        CHECK(log.find("fake") == std::string::npos);
        fs::remove(profile / ".wsmacconfig");
    }
    {   // P4 D2: the developer tools route needs the licence consent; the job feeds the script.
        const auto wait_job = [&](const wsm::http::HttpResponse& started) {
            nlohmann::json t;
            const auto id = nlohmann::json::parse(started.body).at("job").get<uint64_t>();
            for (int i = 0; i < 100; ++i) {
                t = nlohmann::json::parse(router.dispatch(req("GET", "/api/jobs?id=" + std::to_string(id), H)).body);
                if (t.at("state") != "running") break;
                Sleep(50);
            }
            return t;
        };
        const auto install = [&](const char* body) { return router.dispatch(req("POST", "/api/devtools/install", with(H, json_ct), body)); };
        const auto no = install("{}");
        CHECK(no.status == 400 && no.body.find("Run again with --accept-license.") != std::string::npos);
        CHECK(install(R"({"accept_license":false})").status == 400);
        CHECK(install(R"({"accept_license":"yes"})").status == 400);
        fs::create_directories(root_path / "src" / "wsm-guest" / "agent");
        std::ofstream(root_path / "src" / "wsm-guest" / "agent" / "wsmac-devtools.sh") << "echo devtools-script\n";
        auto off = wait_job(install(R"({"accept_license":true})"));   // the guest is not connected here
        CHECK(off.at("kind") == "devtools" && off.at("result").at("error") == "Start macOS first.");
        std::string seen;
        ctx.guest_script = [&](const std::string& in, DWORD, const std::function<void(const std::string&)>& on_line) {
            seen = in;
            on_line("STAGE Installing Homebrew.");
            on_line("DEVTOOLS clt=26.1.0 brew=7.0.20");
            return 0;
        };
        auto done = wait_job(install(R"({"accept_license":true})"));
        CHECK(done.at("result") == nlohmann::json({{"ok", true}, {"clt", "26.1.0"}, {"brew", "7.0.20"}}));
        CHECK(seen.rfind("WSMAC_ACCEPT_LICENSE='yes'\n", 0) == 0 && seen.find("WSMAC_BREW_TEAM_ID='927JGANW46'\n") != std::string::npos);
        CHECK(seen.find("echo devtools-script\n") != std::string::npos);
        std::ifstream marker(runtime.current().config_dir() / "devtools");
        std::string line;
        CHECK(std::getline(marker, line) && line == "DEVTOOLS clt=26.1.0 brew=7.0.20");
        ctx.guest_script = [&](const std::string&, DWORD, const std::function<void(const std::string&)>& on_line) {
            on_line("ERROR Homebrew's installer has the wrong SHA-256 (00).");
            return 4;
        };
        auto bad = wait_job(install(R"({"accept_license":true})"));
        CHECK(bad.at("result").at("ok") == false && bad.at("result").at("error") == "Homebrew's installer has the wrong SHA-256 (00).");
        ctx.guest_script = nullptr;
    }
    const auto wait_for = [&](const wsm::http::HttpResponse& started) {
        nlohmann::json t;
        const auto id = nlohmann::json::parse(started.body).at("job").get<uint64_t>();
        for (int i = 0; i < 200; ++i) {
            t = nlohmann::json::parse(router.dispatch(req("GET", "/api/jobs?id=" + std::to_string(id), H)).body);
            if (t.at("state") != "running") break;
            Sleep(50);
        }
        return t;
    };
    {   // P4 K1: file checks answer at once; the job sends both passwords on the guest's stdin only.
        const auto import = [&](const std::string& body) { return router.dispatch(req("POST", "/api/keychain/import", with(H, json_ct), body)); };
        CHECK(import("{}").status == 400);
        CHECK(import(R"({"file":"C:\\x\\cert.cer"})").status == 400);
        CHECK(import(R"({"file":"relative.p12"})").status == 400);
        const fs::path p12 = root_path / "test.p12";
        CHECK(import(nlohmann::json{{"file", p12.string()}}.dump()).status == 400);   // missing
        std::ofstream(p12, std::ios::binary) << std::string(1024 * 1024 + 1, 'x');
        CHECK(import(nlohmann::json{{"file", p12.string()}}.dump()).status == 400);   // over 1 MiB
        std::ofstream(p12, std::ios::binary | std::ios::trunc) << "P12";
        fs::create_directories(root_path / "src" / "wsm-guest" / "agent");
        std::ofstream(root_path / "src" / "wsm-guest" / "agent" / "wsmac-keychain.sh") << "echo keychain-script\n";
        // No runtime password on this test root: the job says so and runs nothing.
        bool ran = false;
        ctx.guest_script = [&](const std::string&, DWORD, const std::function<void(const std::string&)>&) { ran = true; return 0; };
        auto nopw = wait_for(import(nlohmann::json{{"file", p12.string()}, {"password", "p12-secret"}}.dump()));
        CHECK(nopw.at("kind") == "keychain" && nopw.at("result").at("ok") == false && !ran);
        const auto guest_dir = wsm::runtime::active_vm(root_path).guest_dir();
        fs::create_directories(guest_dir);
        std::ofstream(guest_dir / "password") << "kc-secret\n";   // P0-era plaintext form, protected on read
        std::string seen;
        ctx.guest_script = [&](const std::string& in, DWORD, const std::function<void(const std::string&)>& on_line) {
            seen = in;
            on_line("KEYCHAIN identity WSMac Test Signing");
            return 0;
        };
        auto ok = wait_for(import(nlohmann::json{{"file", p12.string()}, {"password", "p12-secret"}}.dump()));
        CHECK(ok.at("result") == nlohmann::json({{"ok", true}, {"result", "identity WSMac Test Signing"}}));
        CHECK(seen.find("WSMAC_KC_PASSWORD='kc-secret'") != std::string::npos && seen.find("WSMAC_P12_PASSWORD='p12-secret'") != std::string::npos);
        CHECK(seen.find("echo keychain-script\n") != std::string::npos && seen.find("UDEy\n") != std::string::npos);   // "P12" in base64
        ctx.guest_script = [&](const std::string& in, DWORD, const std::function<void(const std::string&)>& on_line) {
            seen = in;
            on_line("KEYCHAIN unlocked");
            return 0;
        };
        auto unlock = wait_for(router.dispatch(req("POST", "/api/keychain/unlock", with(H, json_ct), "{}")));
        CHECK(unlock.at("result").at("result") == "unlocked" && seen.rfind("WSMAC_KC_MODE=unlock\n", 0) == 0);
        ctx.guest_script = nullptr;
    }
    return 0;
}
