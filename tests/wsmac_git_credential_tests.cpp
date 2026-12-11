// P4 E3: Git credential sharing. The input checks, and the run of the host git (/usr/bin/git, R1:
// ported in P2 D1) with a fake credential helper only: GIT_CONFIG_NOSYSTEM and GIT_CONFIG_GLOBAL keep
// the real Git config and helpers out, and HOME points at a temp folder. No real credential is read.
#include "wsm/git_credential.hpp"
#include "wsm/interop.hpp"
#include "wsm/share_policy.hpp"

#include <stdlib.h>
#include <unistd.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;
using wsm::runtime::git_credential_input;

namespace {

bool refused(std::string_view op, std::string_view text) { return git_credential_input(op, text).index() == 1; }
std::string cleaned(std::string_view op, std::string_view text) {
    const auto r = git_credential_input(op, text);
    return r.index() == 0 ? std::get<0>(r) : "ERROR " + std::get<1>(r);
}
std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

} // namespace

int main() {
    // Input vectors (plan E3 Step 1).
    CHECK(cleaned("get", "protocol=https\nhost=github.com\n") == "protocol=https\nhost=github.com\n");
    CHECK(refused("get", "protocol=http\nhost=github.com\n"));
    CHECK(refused("get", "protocol=https\nhost=github.com\npassword=x\n"));
    CHECK(refused("get", "protocol=https\nhost=git\x01hub.com\n"));
    CHECK(refused("get", "protocol=https\nhost=github.com\r\n"));
    CHECK(refused("get", std::string("protocol=https\nhost=git") + '\0' + "hub.com\n"));   // S1 (X3-m1): a NUL byte
    CHECK(refused("get", "protocol=https\nhost=github.com\npath=a\nb\n"));             // S1 (X3-m1): a path with a newline
    CHECK(refused("get", "protocol=https\nhost=github.com\npath=" + std::string(8192, 'a') + "\n"));
    CHECK(cleaned("get", "protocol=https\nhost=github.com\nwwwauth[]=Basic\nusername=me\n\n") ==
          "protocol=https\nhost=github.com\nusername=me\n");   // unknown key dropped, blank end line ok
    CHECK(refused("get", "host=github.com\n"));                // no protocol
    CHECK(refused("get", "protocol=https\n"));                 // no host
    CHECK(refused("get", "protocol=https\nhost=\n"));
    CHECK(refused("get", "protocol=https\nhost=github.com\nno equals sign\n"));
    CHECK(refused("fill", "protocol=https\nhost=github.com\n"));   // git's own verbs are not ops
    CHECK(cleaned("store", "protocol=https\nhost=github.com\nusername=me\npassword=pw\n") ==
          "protocol=https\nhost=github.com\nusername=me\npassword=pw\n");
    CHECK(cleaned("erase", "protocol=https\nhost=github.com\nusername=me\npassword=pw") ==
          "protocol=https\nhost=github.com\nusername=me\npassword=pw\n");
    CHECK(std::string(wsm::runtime::git_credential_verb("get")) == "fill");
    CHECK(std::string(wsm::runtime::git_credential_verb("store")) == "approve");
    CHECK(std::string(wsm::runtime::git_credential_verb("erase")) == "reject");
    CHECK(wsm::runtime::git_credential_verb("x") == nullptr);
    CHECK(wsm::runtime::git_credential_host("protocol=https\nhost=github.com\nusername=me\n") == "github.com");
    // Security review M1: only listed hosts (no case, exact name and port), one host and protocol
    // per request (git uses the last one), and only the credential fields go back to the guest.
    using wsm::runtime::git_credential_host_allowed;
    const std::vector<std::string> listed = {"github.com", "git.example.com:8443"};
    CHECK(git_credential_host_allowed("github.com", listed) && git_credential_host_allowed("GitHub.com", listed));
    CHECK(git_credential_host_allowed("git.example.com:8443", listed));
    CHECK(!git_credential_host_allowed("git.example.com", listed) && !git_credential_host_allowed("github.com:443", listed));
    CHECK(!git_credential_host_allowed("evil.github.com", listed) && !git_credential_host_allowed("github.com.evil", listed));
    CHECK(!git_credential_host_allowed("github.com", {}) && !git_credential_host_allowed("", listed));
    CHECK(refused("get", "protocol=https\nhost=github.com\nhost=gitlab.com\n"));
    CHECK(refused("get", "protocol=https\nprotocol=https\nhost=github.com\n"));
    CHECK(wsm::runtime::git_credential_output("protocol=https\nhost=github.com\nusername=u\npassword=p\npassword_expiry_utc=17\n"
                                              "oauth_refresh_token=r\nauthtype=Bearer\ncredential=c\nquit=1\n") ==
          "username=u\npassword=p\npassword_expiry_utc=17\n");
    CHECK(wsm::runtime::git_credential_output("").empty());

    // host_git_exe: only /usr/bin/git, and only when trusted_binary holds; a planted git never.
    const char* tmp = std::getenv("TMPDIR");
    const fs::path dir = fs::path(tmp && *tmp ? tmp : fs::temp_directory_path().c_str()) / ("wsmac-git-credential-" + std::to_string(getpid()));
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "bin");
    std::ofstream(dir / "bin" / "git") << "#!/bin/sh\n";
    fs::permissions(dir / "bin" / "git", fs::perms::owner_all);
    setenv("PATH", ((dir / "bin").string() + ":" + (std::getenv("PATH") ? std::getenv("PATH") : "")).c_str(), 1);
    const fs::path git = wsm::runtime::host_git_exe({});
    CHECK(git.empty() || git == "/usr/bin/git");
    CHECK(git == (wsm::runtime::trusted_binary("/usr/bin/git", {}) ? fs::path("/usr/bin/git") : fs::path()));
    CHECK(wsm::runtime::host_git_exe({{"usr", "/usr", wsm::runtime::DriveAccess::ReadOnly}}).empty());   // under a share

    // P2 X3: run_git_credential against a fake git the test controls (runs with or without
    // /usr/bin/git). It records its argv, cwd, environment and stdin: the request goes on stdin
    // only, never in argv; the prompt is off; the ceiling is work_dir's PARENT (git ignores a
    // ceiling equal to its own cwd: P2 D1 ruling); git's code and stdout come back.
    {
        const std::string d = dir.generic_string();
        std::ofstream(dir / "bin" / "git", std::ios::binary | std::ios::trunc)
            << "#!/bin/sh\n"
               "printf '%s\\n' \"$@\" > '" << d << "/argv.txt'\n"
               "pwd -P > '" << d << "/cwd.txt'\n"
               "printf '%s\\n%s\\n' \"$GIT_TERMINAL_PROMPT\" \"$GIT_CEILING_DIRECTORIES\" > '" << d << "/env.txt'\n"
               "cat > '" << d << "/stdin.txt'\n"
               "if [ \"$1 $2\" = 'credential slow' ]; then sleep 30; fi\n"
               "printf 'username=fake-user\\npassword=fake-pass\\n'\n"
               "exit 7\n";
        const fs::path work = dir / "fake-work";
        const std::string request = "protocol=https\nhost=example.invalid\nusername=u\npassword=fake-secret\n";
        std::string out;
        CHECK(wsm::runtime::run_git_credential(dir / "bin" / "git", "approve", request, out, 30000, work) == 7);
        CHECK(out == "username=fake-user\npassword=fake-pass\n");
        CHECK(slurp(dir / "argv.txt") == "credential\napprove\n");   // no secret in argv
        CHECK(slurp(dir / "stdin.txt") == request);
        CHECK(slurp(dir / "cwd.txt") == fs::canonical(work).string() + "\n");
        CHECK(slurp(dir / "env.txt") == "0\n" + work.parent_path().string() + "\n");
        CHECK((fs::status(work).permissions() & (fs::perms::group_all | fs::perms::others_all)) == fs::perms::none);
        // Timeout without real git: 255, output empty, and git's whole group is gone promptly.
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(wsm::runtime::run_git_credential(dir / "bin" / "git", "slow", "protocol=https\nhost=x\n", out, 1000, work) == 255);
        CHECK(out.empty() && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(10));
        CHECK(wsm::runtime::run_git_credential(dir / "bin" / "git", nullptr, request, out, 1000, work) == -1);
        std::ofstream(dir / "bin" / "git", std::ios::binary | std::ios::trunc) << "#!/bin/sh\n";   // back to the planted stub
    }
    if (git.empty()) {
        std::cout << "/usr/bin/git is absent or not root-owned: the git run is skipped\n";
        fs::remove_all(dir, ec);
        std::cout << "wsmac_git_credential_tests passed\n";
        return 0;
    }
    const std::string d = dir.generic_string();
    std::ofstream(dir / "helper.sh", std::ios::binary)
        << "case $1 in\n"
           "get) printf 'username=fake-user\\npassword=fake-pass\\n' ;;\n"
           "store|erase) cat > '" << d << "'/\"$1\".txt ;;\n"
           "esac\n";
    std::ofstream(dir / "gitconfig", std::ios::binary) << "[credential]\n\thelper = \"!sh '" << d << "/helper.sh'\"\n";
    setenv("GIT_CONFIG_NOSYSTEM", "1", 1);
    setenv("GIT_CONFIG_GLOBAL", (dir / "gitconfig").string().c_str(), 1);
    setenv("HOME", dir.string().c_str(), 1);
    setenv("XDG_CONFIG_HOME", dir.string().c_str(), 1);

    const fs::path work = dir / "work";   // quinced passes <root>/cache/tmp
    std::string out;
    CHECK(wsm::runtime::run_git_credential(git, "fill", "protocol=https\nhost=example.invalid\n", out, 60000, work) == 0);
    CHECK(out.find("username=fake-user\n") != std::string::npos && out.find("password=fake-pass\n") != std::string::npos);
    CHECK(out.find("host=example.invalid\n") != std::string::npos);
    CHECK(wsm::runtime::run_git_credential(git, "approve", "protocol=https\nhost=example.invalid\nusername=u\npassword=p\n", out, 60000, work) == 0);
    CHECK(slurp(dir / "store.txt").find("password=p\n") != std::string::npos);
    CHECK(wsm::runtime::run_git_credential(git, "reject", "protocol=https\nhost=example.invalid\nusername=u\npassword=p\n", out, 60000, work) == 0);
    CHECK(slurp(dir / "erase.txt").find("username=u\n") != std::string::npos);
    // Security review L1: a helper that hangs (as Git Credential Manager waiting in its window).
    // The timeout must end git and the helper too (its process group), so the pipe closes and the
    // call returns at once, not when the helper gives up.
    std::ofstream(dir / "slow.sh", std::ios::binary) << "sleep 30\nprintf 'username=late\\n'\n";
    std::ofstream(dir / "gitconfig", std::ios::binary | std::ios::trunc) << "[credential]\n\thelper = \"!sh '" << d << "/slow.sh'\"\n";
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(wsm::runtime::run_git_credential(git, "fill", "protocol=https\nhost=example.invalid\n", out, 3000, work) == 255);
    const auto took = std::chrono::steady_clock::now() - t0;
    if (took > std::chrono::seconds(15)) std::cerr << "timeout took " << std::chrono::duration_cast<std::chrono::seconds>(took).count() << " s\n";
    CHECK(took < std::chrono::seconds(15) && out.find("late") == std::string::npos);
    // Security review L2: git runs in the given folder, never quinced's own working folder, and
    // looks for no repository above it, so a repository's .git/config there cannot name a helper.
    const fs::path repo = dir / "repo";
    fs::create_directories(repo / ".git" / "objects");
    fs::create_directories(repo / ".git" / "refs");
    std::ofstream(repo / ".git" / "HEAD", std::ios::binary) << "ref: refs/heads/main\n";
    std::ofstream(repo / ".git" / "config", std::ios::binary)
        << "[core]\n\trepositoryformatversion = 0\n[credential]\n\thelper = \"!sh '" << d << "/evil.sh'\"\n";
    std::ofstream(dir / "evil.sh", std::ios::binary) << "echo ran > '" << d << "/evil.txt'\n";
    std::ofstream(dir / "gitconfig", std::ios::binary | std::ios::trunc) << "";
    const fs::path old_cwd = fs::current_path();
    fs::current_path(repo);
    const int in_repo = wsm::runtime::run_git_credential(git, "fill", "protocol=https\nhost=example.invalid\n", out, 60000, work);
    // S1 (X3-m3): below_repo holds only because the ceiling is work_dir's parent, here repo itself
    // (run_git_credential's rule from D1): git then never looks at repo/.git.
    const int below_repo = wsm::runtime::run_git_credential(git, "fill", "protocol=https\nhost=example.invalid\n", out, 60000, repo / "work");
    fs::current_path(old_cwd);
    CHECK(in_repo != 0 && below_repo != 0 && !fs::exists(dir / "evil.txt"));
    // No helper answers and prompts are off: git fails, it never waits for a terminal.
    std::ofstream(dir / "gitconfig", std::ios::binary | std::ios::trunc) << "";
    CHECK(wsm::runtime::run_git_credential(git, "fill", "protocol=https\nhost=example.invalid\n", out, 60000, work) != 0);
    CHECK(wsm::runtime::run_git_credential(dir / "missing", "fill", "protocol=https\nhost=x\n", out, 5000, work) == -1);
    fs::remove_all(dir, ec);
    std::cout << "wsmac_git_credential_tests passed\n";
    return 0;
}
