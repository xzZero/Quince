#pragma once
// quince --integrate (P2 F2) and --ssh-proxy; in quince-core so quinced's SSH page (P3 N3) shares them with the CLI.
#include <cstdint>
#include <filesystem>
#include <optional>
#include <ostream>
#include <string>
#include <vector>

namespace wsmac {

// --integrate (F2): an Include line at the top of ~/.ssh/config pointing at Quince's own ssh
// config ("Host quince-guest"), and a .desktop shell launcher (Linux's take on WSMac's Windows
// Terminal profile). F-20: other instances (runtime/config/instances/*, P4) get
// "Host quince-guest-<name>" in the same Quince-owned file.
struct IntegrateHost {
    std::string instance;
    std::filesystem::path key;
    std::filesystem::path known_hosts;
};
struct IntegratePaths {
    std::filesystem::path ssh_config;    // $HOME/.ssh/config (written through its realpath if it is a symlink)
    std::filesystem::path include_file;  // $XDG_CONFIG_HOME/quince/ssh_config (Quince-owned, rewritten whole)
    std::filesystem::path desktop_file;  // $XDG_DATA_HOME/applications/quince-shell.desktop
    std::filesystem::path exe;           // /proc/self/exe
    std::filesystem::path key;           // ssh_private_key_path(root); empty: setup not finished
    std::filesystem::path known_hosts;   // I12: the pinned guest host key
    std::vector<IntegrateHost> hosts;    // F-20: the other instances that have a guest key
};
// Empty (or relative) XDG values fall back to $HOME/.config and $HOME/.local/share; an empty or
// relative home gives nullopt (and why, on err).
std::optional<IntegratePaths> integrate_paths(const std::string& home, const std::string& xdg_config_home,
                                              const std::string& xdg_data_home, const std::string& root,
                                              const std::filesystem::path& exe, std::ostream& err);
// Single-quoted for sh (' -> '\''), % -> %%; nullopt if it holds a newline, '"', '\' or '${'.
std::optional<std::string> ssh_config_quote(const std::string& path);
// Backs the config up once (or notes that there was none), then writes exactly one block, in the
// file's own line ends, at the very top. The block (managed by quince: rewritten or removed
// whole) is the lines from "# >>> quince >>>" through "# <<< quince <<<", each at the start of a
// line; a start line with no end line after it is left alone, with a warning on err. remove
// takes the block out and gives back the original bytes when the file was not edited since;
// otherwise it keeps the edits. Both are safe to repeat.
bool integrate(const IntegratePaths& p, std::ostream& err);
bool integrate_remove(const IntegratePaths& p, std::ostream& err);
// --ssh-proxy: copies in_fd -> 127.0.0.1:port and back to out_fd until the guest closes; EOF on
// in_fd half-closes. 0, or 255 when nothing answers on port (nothing is written to out_fd then).
int relay_ssh(int in_fd, int out_fd, uint16_t port);
// True when ~/.ssh/config holds the managed block (start and end line): "SSH from this computer" is on.
bool integrated(const IntegratePaths& p);

} // namespace wsmac
