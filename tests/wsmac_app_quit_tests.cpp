// Graceful app quit (TD-25, L-117): AppleScript quit only; SIGTERM only on the user's force quit.
#include "wsm/guest_link.hpp"
#include "wsm/window_streamer.hpp"

#include <iostream>
#include <string>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

int main() {
    using wsm::runtime::graceful_quit_script;
    using wsm::runtime::quit_request_confirmed;
    constexpr auto npos = std::string::npos;
    // L-117: the quit request never kills the app. It runs in the foreground so its exit code
    // tells whether macOS delivered the quit; the app may keep running with its save prompt.
    const std::string s = graceful_quit_script("com.apple.TextEdit");
    CHECK(s.find("tell application id \\\"com.apple.TextEdit\\\" to quit") != npos);
    CHECK(s.find("ignoring application responses") != npos);
    CHECK(s.find("kill") == npos && s.find("nohup") == npos && s.find("sleep") == npos && s.back() != '&' && s.find(" & ") == npos);
    // An unsafe bundle id gets no command at all (before: SIGTERM).
    CHECK(graceful_quit_script("x'; rm -rf ~; '").empty());
    CHECK(graceful_quit_script("").empty());
    CHECK(graceful_quit_script(std::string(201, 'a')).empty());
    CHECK(graceful_quit_script("org.mozilla.firefox-esr_2").find("osascript") != npos);

    // Only osascript's success confirms the quit; no consent (-1743 exits 1), a timeout, a lost
    // SSH connection (255) or a spawn failure (-1) leave it unconfirmed.
    CHECK(quit_request_confirmed(0));
    for (int rc : {1, 2, 124, 255, -1, -2}) CHECK(!quit_request_confirmed(rc));

    // Unconfirmed quits are kept for the user; force quit only takes a listed pid, once.
    wsm::runtime::QuitLedger ledger;
    ledger.add(501, "com.apple.TextEdit", 1000);
    ledger.add(502, "com.apple.Preview", 2000);
    CHECK(ledger.list(2000).size() == 2 && ledger.list(2000)[0].bundle == "com.apple.TextEdit");
    CHECK(!ledger.take(999, 2000));
    CHECK(ledger.take(501, 2000) && !ledger.take(501, 2000));
    CHECK(ledger.list(2000).size() == 1);
    ledger.add(502, "com.apple.Preview", 3000);                      // same pid again: one entry
    CHECK(ledger.list(3000).size() == 1);
    CHECK(ledger.list(3000 + wsm::runtime::QuitLedger::kKeepMs + 1).empty());   // expired
    CHECK(!ledger.take(502, 3000 + wsm::runtime::QuitLedger::kKeepMs + 1));
    CHECK(wsm::runtime::force_quit_script(502) == "kill -TERM 502");

    // P2 review L7: only a leading $HOME stays live in guest paths.
    using wsm::runtime::dq_home;
    CHECK(dq_home("$HOME/Linux/S/$HOMEx.txt") == "\"$HOME/Linux/S/\\$HOMEx.txt\"");
    CHECK(dq_home("$HOME") == "\"$HOME\"" && dq_home("$HOMEDIR/x") == "\"\\$HOMEDIR/x\"");
    CHECK(dq_home("/a/$HOME/`b`\"c\\") == "\"/a/\\$HOME/\\`b\\`\\\"c\\\\\"");

    // WSMac L-116: home links come from the paths the host knows; the network volume is never listed
    // (macOS refuses that over SSH and zsh then aborted the whole line). /Volumes is C2's.
    using wsm::runtime::home_links_script;
    const std::string links = home_links_script(
        {{"Windows Desktop", ""}, {"Windows Documents", "$HOME/Linux/a$(b) c/Docs"}});
    CHECK(links.find("Windows/*") == npos && links.find("Windows\"/*") == npos && links.find("ls ") == npos);
    CHECK(links.find("/Volumes") == npos);   // one owner: wsmac-guest-setup.sh
    CHECK(links.find("\"$HOME/Linux/a\\$(b) c/Docs\"") != npos && links.find("a$(b)") == npos);   // quoted, never run
    // Made without looking inside the volume; one with no share is removed only when it points
    // into ~/Linux (P0 left links into C/ and G/).
    CHECK(links.find("ln -sfn \"$HOME/Linux/a\\$(b) c/Docs\" \"$HOME/Windows Documents\"") != npos && links.find("[ -d") == npos);
    CHECK(links.find("[ -L \"$HOME/Windows Desktop\" ] && case \"$(readlink \"$HOME/Windows Desktop\")\" in \"$HOME/Linux/\"*|\"$HOME/Windows/\"*) rm -f \"$HOME/Windows Desktop\";; esac") != npos);
    // Each step stands alone: nothing aborts the rest.
    CHECK(links.find("exit") == npos && links.find("set -e") == npos);
    CHECK(home_links_script({}) == "true");
    std::cout << "wsmac_app_quit_tests passed\n";
    return 0;
}
