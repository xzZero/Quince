// mount_guest_share's guest commands (review H1): mounting never unmounts, and off unmounts once.
#include "wsm/guest_link.hpp"
#include "wsm/host_proxy.hpp"
#include "wsm/window_streamer.hpp"   // plan_drop and drop_open_command stay WindowStreamer's (P3)

#include <iostream>
#include <string>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

int main() {
    wsm::runtime::set_default_gsettings_runner([](const std::vector<std::string>&) { return std::string(); });   // N2: never the real dconf
    const std::string url = "http://10.0.2.2:17522/0123456789abcdef/";
    const auto on = wsm::runtime::share_mount_commands(true, url, "$HOME/Linux/WSMac-share/Desktop", "", "");
    CHECK(on.size() == 3 && on[0].find("mount_webdav") != std::string::npos && on[0].find(url) != std::string::npos);
    for (const auto& c : on) CHECK(c.find("/Volumes") == std::string::npos);
    for (size_t i = 1; i < on.size(); ++i) CHECK(on[i].find("umount") == std::string::npos);
    // The volume is "Quince", still mounted at ~/Linux (I11); the home links are "Linux *".
    CHECK(on[0].find("/sbin/mount_webdav -S -v Quince '" + url + "' ~/Linux") != std::string::npos);
    CHECK(on[0].find("mount | grep -q \" on $HOME/Linux \"") != std::string::npos);
    // Migration from the old ~/Windows mountpoint: unmount a webdav mount there, rmdir only (fails on a non-empty folder).
    CHECK(on[0].find("grep -q \" on $HOME/Windows (webdav\"; then umount ~/Windows; fi") != std::string::npos);
    CHECK(on[0].find("[ ! -L ~/Windows ] && rmdir ~/Windows") != std::string::npos && on[0].find("rm -r") == std::string::npos);
    CHECK(on[2].find(".finder-sidebar-linux") != std::string::npos);
    CHECK(on[1].find("ln -sfn \"$HOME/Linux/WSMac-share/Desktop\" \"$HOME/Linux Desktop\"") != std::string::npos);
    CHECK(on[1].find("\"$HOME/Linux Documents\"") != std::string::npos && on[1].find("\"$HOME/Linux Downloads\"") != std::string::npos);
    CHECK(on[2].find("\"$HOME/Linux Documents\"") != std::string::npos);
    for (const auto& c : on) CHECK(c.find("Windows Desktop") == std::string::npos && c.find("Windows Documents") == std::string::npos);
    const auto off = wsm::runtime::share_mount_commands(false, url, "", "", "");
    CHECK(off.size() == 1 && off[0].find("umount \"$HOME/$m\"") != std::string::npos && off[0].find("for m in Linux Windows") != std::string::npos && off[0].find("mount_webdav") == std::string::npos &&
          off[0].find("/Volumes") == std::string::npos);

    // L-110 drops: inside a share opened in place (files and folders), outside copied to
    // ~/Downloads/WSM under a safe name first; a folder outside every share is skipped.
    using wsm::runtime::plan_drop;
    const auto in_share = plan_drop("$HOME/Linux/WSMac-share/a b.txt", "a b.txt", false);
    CHECK(in_share && in_share->open_path == "$HOME/Linux/WSMac-share/a b.txt" && in_share->copy_name.empty());
    const auto dir_in_share = plan_drop("$HOME/Linux/WSMac-share/dir", "dir", true);
    CHECK(dir_in_share && dir_in_share->open_path == "$HOME/Linux/WSMac-share/dir" && dir_in_share->copy_name.empty());
    const auto outside = plan_drop("", "a b;$(x)\xc3\xa9.txt", false);
    CHECK(outside && outside->copy_name == "a_b___x___.txt" && outside->open_path == "$HOME/Downloads/WSM/a_b___x___.txt");
    CHECK(!plan_drop("", "dir", true));
    CHECK(!plan_drop("", "", false));
    CHECK(!plan_drop("", "..", false) && !plan_drop("", "...", false));   // never a name that leaves Downloads/WSM
    // Finder reveals the items, another app opens them, a bad bundle id falls back to the default app.
    using wsm::runtime::drop_open_command;
    CHECK(drop_open_command("com.apple.finder", " \"x\"") == "open -R \"x\"");
    CHECK(drop_open_command("com.example.App", " \"x\"") == "open -b com.example.App \"x\"");
    CHECK(drop_open_command("bad;id", " \"x\"") == "open \"x\"");
    CHECK(drop_open_command("", " \"x\"") == "open \"x\"");
    std::cout << "wsmac_share_mount_tests passed\n";
    return 0;
}
