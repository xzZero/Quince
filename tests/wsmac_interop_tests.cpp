// Guest-to-Linux interop (P2 D1): the allowlist plan (pure, no process is started), realpath
// containment in the share, trusted_binary, the fixed program paths, the launch argv and the
// launch fallbacks, and the body decoding. The route checks are in wsmac_wsmd_routes_interop_tests.cpp.
#include "wsm/interop.hpp"

#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <climits>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <variant>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;
using wsm::runtime::InteropPlan;
using wsm::runtime::InteropRule;

namespace {

std::optional<std::string> real(const std::string& p) {
    char buf[PATH_MAX];
    if (!::realpath(p.c_str(), buf)) return std::nullopt;
    return std::string(buf);
}
bool is_dir(const std::string& p) {
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

} // namespace

static int run(const fs::path& base) {
    const fs::path root = fs::canonical(base) / "share";
    fs::create_directories(root / "proj");
    std::ofstream(root / "x") << "x";
    std::ofstream(root / "f.txt") << "f";
    std::ofstream(root / "run.desktop") << "[Desktop Entry]\n";
    fs::create_directory_symlink("/etc", root / "link");
    fs::create_symlink(root / "f.txt", root / "filelink");
    const std::string r = root.string();
    const std::vector<wsm::runtime::Share> shares = {{"Quince-share", root, wsm::runtime::DriveAccess::ReadWrite}};
    const std::vector<InteropRule> rules = {{"xdg-open", "/usr/bin/xdg-open", {}, true},
                                            {"code", "/usr/share/code/bin/code", {"-n", "-r", "-g"}, false}};
    const auto plan = [&](std::vector<std::string> argv, const std::string& cwd = "/Volumes/Quince-share/proj") {
        return wsm::runtime::plan_interop(argv, cwd, rules, shares, real, is_dir);
    };
    const auto ok = [](const std::variant<InteropPlan, std::string>& p) { return std::holds_alternative<InteropPlan>(p); };
    const auto P = [](const std::variant<InteropPlan, std::string>& p) { return std::get<InteropPlan>(p); };

    const auto dot = plan({"code", "."});
    CHECK(ok(dot) && P(dot).rule->name == "code" && P(dot).args == std::vector<std::string>{r + "/proj"});
    CHECK(ok(plan({"code", "-n", "/Volumes/Quince-share/x"})));
    CHECK(P(plan({"code", "-n", "/Volumes/Quince-share/x"})).args == (std::vector<std::string>{"-n", r + "/x"}));
    const auto line = plan({"code", "-g", "/Volumes/Quince-share/f.txt:12:3"});
    CHECK(ok(line) && P(line).args == (std::vector<std::string>{"-g", r + "/f.txt:12:3"}));
    CHECK(P(plan({"code", "-g", "/Volumes/Quince-share/f.txt:7"})).args[1] == r + "/f.txt:7");
    CHECK(!ok(plan({"code", "-g", "/Volumes/Quince-share/f.txt:12:3:4"})));   // at most line and column
    CHECK(ok(plan({"code"})));

    CHECK(!ok(plan({"code", "--install-extension", "x"})));
    CHECK(!ok(plan({"code", "/etc/passwd"})));
    CHECK(!ok(plan({"code", "/Volumes/Other/x"})));
    CHECK(!ok(plan({"code", "/Volumes/Quince-share/a/../../b"})));
    CHECK(!ok(plan({"code", "../x"})));
    CHECK(!ok(plan({"code", "x", "x", "x", "x", "x", "x", "x", "x", "x"}, "/Volumes/Quince-share")));                // 9 paths
    CHECK(ok(plan({"code", "x", "x", "x", "x", "x", "x", "x", "x"}, "/Volumes/Quince-share")));                     // 8 is the limit
    CHECK(!ok(plan({"sh", "-c", "x"})));
    CHECK(!ok(plan({"CODE", "."})));
    CHECK(!ok(plan({})));
    CHECK(!ok(plan({""})));                                                 // upstream vector: an empty name
    CHECK(!ok(plan({"code", "-oProxyCommand=calc"})));                      // upstream vector: a joined option
    CHECK(!ok(plan({"code", ""})));
    CHECK(!ok(plan({"code", "/Volumes/Quince-share/missing"})));          // must exist
    CHECK(!ok(plan({"code", "."}, "/etc")));                               // cwd must map for relative paths
    CHECK(ok(plan({"code", "/Volumes/Quince-share/x"}, "/etc")));          // absolute paths need no cwd
    CHECK(!ok(wsm::runtime::plan_interop({"code", "."}, "/Volumes/Quince-share/proj", rules, {}, real, is_dir)));   // sharing off

    // Review Focus 1, symlink containment: a link anywhere in the path that leaves the share fails.
    CHECK(!ok(plan({"code", "/Volumes/Quince-share/link/passwd"})));
    CHECK(!ok(plan({"xdg-open", "/Volumes/Quince-share/link"})));
    CHECK(!ok(plan({"xdg-open", "/Volumes/Quince-share/filelink"})));     // a link to a file
    const auto share_root = plan({"xdg-open", "/Volumes/Quince-share"});
    CHECK(ok(share_root) && P(share_root).rule->show_folder && P(share_root).args == std::vector<std::string>{r});
    CHECK(ok(plan({"xdg-open", "."})));
    CHECK(!ok(plan({"xdg-open", "/Volumes/Quince-share/run.desktop"})));   // a file would be opened, i.e. run
    CHECK(!ok(plan({"xdg-open", "https://x"})));
    CHECK(!ok(plan({"xdg-open"})));
    CHECK(!ok(plan({"xdg-open", ".", "."})));

    // trusted_binary: root-owned and not group/other-writable up to "/", and outside every share.
    std::ofstream(base / "mine") << "x";
    CHECK(!wsm::runtime::trusted_binary((base / "mine").string(), shares));
    CHECK(wsm::runtime::trusted_binary("/usr/bin/env", shares));
    CHECK(!wsm::runtime::trusted_binary("/usr/bin/env", {{"usr", "/usr", wsm::runtime::DriveAccess::ReadOnly}}));
    CHECK(!wsm::runtime::trusted_binary((base / "missing").string(), shares));
    // S1 (D1 minor): a link to a trusted file, in a folder the user can write, can be re-pointed
    // between the check and the launch: the unresolved path's parents count too.
    fs::create_symlink("/usr/bin/env", base / "env-link");
    CHECK(!wsm::runtime::trusted_binary((base / "env-link").string(), shares));
    // S1r-1: lexically_normal drops ".." without following links (<link-to-dir>/.. is not the link
    // target's parent), so any ".." is refused, even one that resolves to a trusted file.
    CHECK(!wsm::runtime::trusted_binary("/usr/bin/../bin/env", shares));
    // gdbus and systemd-run are checked like the rule's program (run_trusted_wait).
    CHECK(wsm::runtime::run_trusted_wait({"/bin/true"}, shares) == 0);
    std::ofstream(base / "ok.sh") << "#!/bin/sh\nexit 0\n";
    fs::permissions(base / "ok.sh", fs::perms::owner_all);
    CHECK(wsm::runtime::run_owned_wait({(base / "ok.sh").string()}) == 0);
    CHECK(wsm::runtime::run_trusted_wait({(base / "ok.sh").string()}, shares) == -1);
    CHECK(wsm::runtime::run_trusted_wait({"/bin/true"}, {{"usr", "/usr", wsm::runtime::DriveAccess::ReadOnly}}) == -1);

    // Review Focus 1, PATH: a code planted first on PATH is never named.
    fs::create_directories(base / "bin");
    std::ofstream(base / "bin" / "code") << "#!/bin/sh\n";
    fs::permissions(base / "bin" / "code", fs::perms::owner_all);
    const std::string old_path = std::getenv("PATH") ? std::getenv("PATH") : "";
    setenv("PATH", ((base / "bin").string() + ":" + old_path).c_str(), 1);
    const auto defaults = wsm::runtime::default_interop_rules();
    setenv("PATH", old_path.c_str(), 1);
    bool has_xdg = false;
    for (const auto& rule : defaults) {
        CHECK(rule.exe.rfind((base / "bin").string(), 0) != 0 && rule.exe.front() == '/');
        if (rule.name == "xdg-open") has_xdg = rule.exe == "/usr/bin/xdg-open" && rule.show_folder && rule.allowed_flags.empty();
        if (rule.name == "code")
            CHECK((rule.exe == "/usr/share/code/bin/code" || rule.exe == "/snap/bin/code") &&
                  rule.allowed_flags == (std::vector<std::string>{"-n", "-r", "-g"}) && !rule.show_folder);
    }
    CHECK(has_xdg);

    // The launch argv.
    CHECK(wsm::runtime::file_uri("/home/u/a b'c/\xC3\xBC") == "file:///home/u/a%20b%27c/%C3%BC");
    const auto show = wsm::runtime::show_folder_argv("/home/u/a b'c");
    CHECK(show.size() == 11 && show[0] == "/usr/bin/gdbus" && show[9] == "['file:///home/u/a%20b%27c']" && show[10] == "''");
    CHECK(show[8] == "org.freedesktop.FileManager1.ShowFolders");
    CHECK(wsm::runtime::systemd_run_argv({"x"}) ==
          (std::vector<std::string>{"/usr/bin/systemd-run", "--user", "--collect", "--quiet", "--", "x"}));

    // launch_app: systemd-run first, then the detached fallback.
    std::vector<std::vector<std::string>> waited, detached;
    const auto wait_rc = [&](int rc) {
        return [&waited, rc](const std::vector<std::string>& a) { waited.push_back(a); return rc; };
    };
    const auto detach_pid = [&](pid_t pid) {
        return [&detached, pid](const std::vector<std::string>& a) { detached.push_back(a); return pid; };
    };
    CHECK(wsm::runtime::launch_app({"x"}, wait_rc(0), detach_pid(42)) && detached.empty());
    CHECK(waited.size() == 1 && waited[0] == wsm::runtime::systemd_run_argv({"x"}));
    CHECK(wsm::runtime::launch_app({"x"}, wait_rc(1), detach_pid(42)));
    CHECK(detached.size() == 1 && detached[0] == std::vector<std::string>{"x"});
    CHECK(!wsm::runtime::launch_app({"x"}, wait_rc(1), detach_pid(-1)));
    const pid_t d = wsm::runtime::spawn_detached({"/bin/true"});
    CHECK(d > 0 && waitpid(d, nullptr, WNOHANG) == -1 && errno == ECHILD);
    CHECK(wsm::runtime::run_owned_wait({"/bin/true"}) == 0 && wsm::runtime::run_owned_wait({"/bin/false"}) == 1);
    CHECK(wsm::runtime::run_owned_wait({"/nonexistent"}) == -1);

    // Body: base64 cwd and argv; anything else is an error.
    auto body = wsm::runtime::decode_interop_body(nlohmann::json{{"cwd", "L3RtcC94"}, {"argv", {"Y29kZQ==", "Lg=="}}});
    CHECK(body && body->first == "/tmp/x" && body->second == (std::vector<std::string>{"code", "."}));
    CHECK(!wsm::runtime::decode_interop_body(nlohmann::json{{"cwd", "L3RtcC94"}}));
    CHECK(!wsm::runtime::decode_interop_body(nlohmann::json{{"cwd", "L3RtcC94"}, {"argv", {7}}}));
    CHECK(!wsm::runtime::decode_interop_body(nlohmann::json{{"cwd", "!!!"}, {"argv", nlohmann::json::array()}}));
    CHECK(wsm::runtime::decode_interop_base64("YQ==") == std::optional<std::string>("a"));
    CHECK(wsm::runtime::decode_interop_base64("YWI=") == std::optional<std::string>("ab"));
    CHECK(wsm::runtime::decode_interop_base64("") == std::optional<std::string>(""));
    CHECK(!wsm::runtime::decode_interop_base64("YQ"));     // not a multiple of 4
    CHECK(!wsm::runtime::decode_interop_base64("Y=Q="));   // padding inside
    CHECK(!wsm::runtime::decode_interop_base64("AA=="));   // a NUL byte
    // S1 (D1 minor): every padding, bad lengths, '=' in the middle, too much padding, bad bytes.
    CHECK(wsm::runtime::decode_interop_base64("YWJj") == std::optional<std::string>("abc"));
    CHECK(wsm::runtime::decode_interop_base64("YWJjZA==") == std::optional<std::string>("abcd"));
    CHECK(wsm::runtime::decode_interop_base64("YWJjZGU=") == std::optional<std::string>("abcde"));
    for (const char* bad : {"Y", "YW", "YWJ", "YWJjZ", "YQ=", "YQ===", "Y===", "A===", "====", "=YQ=", "YQ==YQ==", "Y=JjZGU=",
                            "YW=j", "YWJ-", "YWJ\n", "YW J"})
        CHECK(!wsm::runtime::decode_interop_base64(bad));
    CHECK(!wsm::runtime::decode_interop_base64(nlohmann::json(7)) && !wsm::runtime::decode_interop_base64(nlohmann::json()));
    return 0;
}

int main() {
    const char* tmp = std::getenv("TMPDIR");
    const fs::path base = fs::path(tmp && *tmp ? tmp : fs::temp_directory_path().c_str()) / ("wsmac-interop-" + std::to_string(getpid()));
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base);
    const int rc = run(base);
    fs::remove_all(base, ec);
    if (rc == 0) std::cout << "wsmac_interop_tests passed\n";
    return rc;
}
