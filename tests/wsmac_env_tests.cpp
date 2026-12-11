// QUINCEENV (P2 D3): which host variables reach the guest, and how /p and /l translate paths.
// Paths are real folders under $TMPDIR: the mapping uses realpath.
#include "wsmac/cli.hpp"

#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;
using Env = std::vector<std::pair<std::string, std::string>>;

int main() {
    const char* tmp = std::getenv("TMPDIR");
    const fs::path base = fs::path(tmp && *tmp ? tmp : fs::temp_directory_path().c_str()) / ("wsmac_env_" + std::to_string(getpid()));
    fs::remove_all(base);
    fs::create_directories(base / "Quince-share" / "go");
    fs::create_directories(base / "Quince-share" / "a");
    fs::create_directories(base / "data" / "b");
    const std::string b = fs::canonical(base).string();
    const std::vector<wsm::runtime::Share> shares = {
        {"Quince-share", base / "Quince-share", wsm::runtime::DriveAccess::ReadWrite},
        {"data", base / "data", wsm::runtime::DriveAccess::ReadOnly}};

    const std::map<std::string, std::string> host = {
        {"GOPATH", b + "/Quince-share/go"}, {"FOO", "a'b"}, {"EVIL", "`id`\nx"}, {"BAD-NAME", "x"},
        {"LIST", b + "/Quince-share/a:" + b + "/data/b"}, {"ETC", "/etc"}, {"OUT", "w"}, {"UML", "\xc3\xbc"},
        {"REL", "go"}, {"LISTBAD", b + "/Quince-share/a:/etc"}, {"NEW", b + "/Quince-share/not-yet"},
    };
    std::string warnings;
    const auto vars = [&](const std::string& spec) {
        std::ostringstream warn;
        auto lookup = [&](const std::string& n) -> std::optional<std::string> {
            const auto it = host.find(n);
            if (it == host.end()) return std::nullopt;
            return it->second;
        };
        Env env = wsmac::quinceenv_vars(spec, lookup, shares, warn);
        warnings = warn.str();
        return env;
    };

    int rc = [&]() -> int {
        CHECK(vars("GOPATH/p:FOO") == (Env{{"GOPATH", "/Volumes/Quince-share/go"}, {"FOO", "a'b"}}));
        CHECK(vars("EVIL") == (Env{{"EVIL", "`id`\nx"}}));   // B1 quotes it
        CHECK(vars("LIST/l") == (Env{{"LIST", "/Volumes/Quince-share/a:/Volumes/data/b"}}));
        CHECK(vars("FOO/u") == (Env{{"FOO", "a'b"}}));
        CHECK(vars("UML") == (Env{{"UML", "\xc3\xbc"}}));
        CHECK(vars("OUT/w").empty());                         // guest-to-host only: not sent
        CHECK(vars("MISSING:FOO") == (Env{{"FOO", "a'b"}}));  // unset: skipped
        CHECK(vars("").empty());
        CHECK(vars("::FOO::") == (Env{{"FOO", "a'b"}}));

        CHECK(vars("BAD-NAME:FOO") == (Env{{"FOO", "a'b"}}) && warnings.find("BAD-NAME") != std::string::npos);
        CHECK(vars("FOO/x").empty() && warnings.find("FOO/x") != std::string::npos);   // unknown flag
        CHECK(vars("FOO/pl").empty() && !warnings.empty());                             // /p and /l conflict
        CHECK(vars("ETC/p").empty() && warnings.find("ETC") != std::string::npos);      // not in a share
        CHECK(vars("REL/p").empty() && warnings.find("REL") != std::string::npos);      // relative
        // A path in a share that does not exist (yet) cannot be resolved: the warning says so.
        CHECK(vars("NEW/p").empty() && warnings == "quince: QUINCEENV: skipping NEW (not an existing path inside a share)\n");
        CHECK(vars("LISTBAD/l").empty() && warnings.find("LISTBAD") != std::string::npos);
        CHECK(vars("PATH:HOME:AWS_SECRET_ACCESS_KEY").empty());   // nothing leaves unless named
        return 0;
    }();
    fs::remove_all(base);
    if (rc) return rc;
    std::cout << "wsmac_env_tests passed\n";
    return 0;
}
