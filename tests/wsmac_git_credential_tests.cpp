// P4 E3: Git credential sharing. The input checks, and the run of Git for Windows' git.exe with a
// fake credential helper only: GIT_CONFIG_NOSYSTEM and GIT_CONFIG_GLOBAL keep the real Git config
// and Git Credential Manager out, and HOME points at a temp folder. No real credential is read.
#include "wsm/git_credential.hpp"

#include <windows.h>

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

int main(int argc, char** argv) {
    // Input vectors (plan E3 Step 1).
    CHECK(cleaned("get", "protocol=https\nhost=github.com\n") == "protocol=https\nhost=github.com\n");
    CHECK(refused("get", "protocol=http\nhost=github.com\n"));
    CHECK(refused("get", "protocol=https\nhost=github.com\npassword=x\n"));
    CHECK(refused("get", "protocol=https\nhost=git\x01hub.com\n"));
    CHECK(refused("get", "protocol=https\nhost=github.com\r\n"));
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

    // The real git.exe with a fake helper (Git for Windows' bash is argv[1]; its git is ..\cmd\git.exe).
    const fs::path bash = argc > 1 ? fs::path(argv[1]) : fs::path();
    const fs::path git = bash.empty() ? fs::path() : bash.parent_path().parent_path() / "cmd" / "git.exe";
    std::error_code ec;
    if (git.empty() || !fs::exists(git, ec)) {
        std::cout << "Git for Windows not configured: the git.exe run is skipped\n";
        std::cout << "wsmac_git_credential_tests passed\n";
        return 0;
    }
    const fs::path dir = fs::temp_directory_path() / ("wsmac-git-credential-" + std::to_string(GetCurrentProcessId()));
    fs::create_directories(dir);
    const std::string d = dir.generic_string();
    std::ofstream(dir / "helper.sh", std::ios::binary)
        << "case $1 in\n"
           "get) printf 'username=fake-user\\npassword=fake-pass\\n' ;;\n"
           "store|erase) cat > '" << d << "'/\"$1\".txt ;;\n"
           "esac\n";
    std::ofstream(dir / "gitconfig", std::ios::binary) << "[credential]\n\thelper = \"!sh '" << d << "/helper.sh'\"\n";
    _putenv_s("GIT_CONFIG_NOSYSTEM", "1");
    _putenv_s("GIT_CONFIG_GLOBAL", (dir / "gitconfig").string().c_str());
    _putenv_s("HOME", dir.string().c_str());
    _putenv_s("XDG_CONFIG_HOME", dir.string().c_str());

    const fs::path work = dir / "work";   // wsmacd passes <root>\cache\tmp
    std::string out;
    CHECK(wsm::runtime::run_git_credential(git, "fill", "protocol=https\nhost=example.invalid\n", out, 60000, work) == 0);
    CHECK(out.find("username=fake-user\n") != std::string::npos && out.find("password=fake-pass\n") != std::string::npos);
    CHECK(out.find("host=example.invalid\n") != std::string::npos);
    CHECK(wsm::runtime::run_git_credential(git, "approve", "protocol=https\nhost=example.invalid\nusername=u\npassword=p\n", out, 60000, work) == 0);
    CHECK(slurp(dir / "store.txt").find("password=p\n") != std::string::npos);
    CHECK(wsm::runtime::run_git_credential(git, "reject", "protocol=https\nhost=example.invalid\nusername=u\npassword=p\n", out, 60000, work) == 0);
    CHECK(slurp(dir / "erase.txt").find("username=u\n") != std::string::npos);
    // Security review L1: a helper that hangs (as Git Credential Manager waiting in its window).
    // cmd\git.exe is only a launcher: the timeout must end the real git and the helper too, so the
    // pipe closes and the call returns at once, not when the helper gives up.
    std::ofstream(dir / "slow.sh", std::ios::binary) << "sleep 40\nprintf 'username=late\\n'\n";
    std::ofstream(dir / "gitconfig", std::ios::binary | std::ios::trunc) << "[credential]\n\thelper = \"!sh '" << d << "/slow.sh'\"\n";
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(wsm::runtime::run_git_credential(git, "fill", "protocol=https\nhost=example.invalid\n", out, 3000, work) == 255);
    const auto took = std::chrono::steady_clock::now() - t0;
    if (took > std::chrono::seconds(15)) std::cerr << "timeout took " << std::chrono::duration_cast<std::chrono::seconds>(took).count() << " s\n";
    CHECK(took < std::chrono::seconds(15) && out.find("late") == std::string::npos);
    // Security review L2: git runs in the given folder, never wsmacd's own working folder, and
    // looks for no repository above it, so a repository's .git\config there cannot name a helper.
    const fs::path repo = dir / "repo";
    fs::create_directories(repo / ".git" / "objects");
    fs::create_directories(repo / ".git" / "refs");
    std::ofstream(repo / ".git" / "HEAD", std::ios::binary) << "ref: refs/heads/main\n";
    std::ofstream(repo / ".git" / "config", std::ios::binary)
        << "[core]\n\trepositoryformatversion = 0\n[credential]\n\thelper = \"!sh '" << d << "/evil.sh'\"\n";
    std::ofstream(dir / "evil.sh", std::ios::binary) << "echo ran > '" << d << "/evil.txt'\n";
    std::ofstream(dir / "gitconfig", std::ios::binary | std::ios::trunc) << "";
    wchar_t old_cwd[MAX_PATH] = {};
    GetCurrentDirectoryW(MAX_PATH, old_cwd);
    CHECK(SetCurrentDirectoryW(repo.c_str()));
    const int in_repo = wsm::runtime::run_git_credential(git, "fill", "protocol=https\nhost=example.invalid\n", out, 60000, work);
    const int below_repo = wsm::runtime::run_git_credential(git, "fill", "protocol=https\nhost=example.invalid\n", out, 60000, repo / "work");
    SetCurrentDirectoryW(old_cwd);
    CHECK(in_repo != 0 && below_repo != 0 && !fs::exists(dir / "evil.txt"));
    // No helper answers and prompts are off: git fails, it never waits for a terminal.
    std::ofstream(dir / "gitconfig", std::ios::binary | std::ios::trunc) << "";
    CHECK(wsm::runtime::run_git_credential(git, "fill", "protocol=https\nhost=example.invalid\n", out, 60000, work) != 0);
    CHECK(wsm::runtime::run_git_credential(dir / "missing.exe", "fill", "protocol=https\nhost=x\n", out, 5000, work) == -1);
    fs::remove_all(dir, ec);
    std::cout << "wsmac_git_credential_tests passed\n";
    return 0;
}
