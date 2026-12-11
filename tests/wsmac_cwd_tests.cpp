// C3: the guest working folder. --cd wins; else the host folder when it is inside a share; else ~.
// Shares and folders are compared after realpath (links into and out of a share), under $TMPDIR.
#include "wsmac/cli.hpp"

#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;

int main() {
    const char* tmp = std::getenv("TMPDIR");
    const fs::path base = fs::path(tmp && *tmp ? tmp : fs::temp_directory_path().c_str()) / ("wsmac_cwd_" + std::to_string(getpid()));
    fs::remove_all(base);
    fs::create_directories(base / "real" / "a");
    fs::create_directories(base / "out");
    fs::create_symlink(base / "real", base / "link");   // the share root is a link to real
    fs::create_symlink("/etc", base / "real" / "l");    // a link out of the share
    const std::string b = base.string();

    using wsm::runtime::DriveAccess;
    const std::vector<wsm::runtime::Share> shares = {{"Quince-share", base / "link", DriveAccess::ReadWrite}};
    std::ostringstream note;
    const auto cwd = [&](std::vector<std::string> a, const std::string& host) {
        note.str("");
        return wsmac::resolve_guest_cwd(wsmac::parse_args(a).opt, host, shares, note);
    };
    const auto hint = [](const std::string& dir) { return "quince: " + dir + " is not in a shared folder; starting in ~\n"; };

    int rc = [&]() -> int {
        // --cd ~ and ~/dir give themselves (L-223).
        CHECK(cwd({"--cd", "~", "pwd"}, b + "/out") == "~" && note.str().empty());
        CHECK(cwd({"--cd", "~/devserver", "pwd"}, b + "/out") == "~/devserver" && note.str().empty());
        CHECK(cwd({"--cd", "~x", "pwd"}, b + "/out") == "~" && note.str() == hint("~x"));   // ~user is not a home path here
        CHECK(cwd({"--cd", "rel", "pwd"}, b + "/out") == "~" && note.str() == hint("rel"));
        // An absolute --cd inside a share is mapped; any other is a guest path, as is.
        CHECK(cwd({"--cd", b + "/real/a", "pwd"}, b + "/out") == "/Volumes/Quince-share/a" && note.str().empty());
        CHECK(cwd({"--cd", b + "/link/a", "pwd"}, b + "/out") == "/Volumes/Quince-share/a");
        CHECK(cwd({"--cd", "/tmp/a b", "pwd"}, b + "/real") == "/tmp/a b" && note.str().empty());
        CHECK(cwd({"--cd", b + "/out", "pwd"}, b + "/real") == b + "/out" && note.str().empty());
        CHECK(cwd({"--cd", b + "/real/l", "pwd"}, b + "/out") == b + "/real/l" && note.str().empty());   // the link out passes through
        // Without --cd: the host folder inside a share.
        CHECK(cwd({"pwd"}, b + "/link") == "/Volumes/Quince-share" && note.str().empty());   // the share root itself
        CHECK(cwd({"pwd"}, b + "/real") == "/Volumes/Quince-share");
        CHECK(cwd({"pwd"}, b + "/real/a") == "/Volumes/Quince-share/a" && note.str().empty());   // Review Focus 5
        CHECK(cwd({}, b + "/real/a") == "/Volumes/Quince-share/a");                          // the shell too
        CHECK(cwd({"pwd"}, b + "/real/l") == "~" && note.str() == hint(b + "/real/l"));       // link out of the share
        CHECK(cwd({"pwd"}, b + "/out") == "~" && note.str() == hint(b + "/out"));
        CHECK(cwd({"pwd"}, b + "/gone") == "~" && note.str() == hint(b + "/gone"));           // no such folder
        CHECK(cwd({"pwd"}, "") == "~" && note.str() == hint("the current folder"));          // a deleted cwd: no path
        return 0;
    }();
    fs::remove_all(base);
    return rc;
}
