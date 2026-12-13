#pragma once
// WSMac's guest helpers (P2 C2): wsmac-guest-setup.sh with its payloads (wsmacpath, wsmac-sim, the interop
// shim, the boot hook and its LaunchDaemon) goes to "ssh ... /bin/sh -s" on stdin, together with
// the share table and the interop token. Nothing secret is in a command line or a file copy.
#include "wsm/guest_ssh.hpp"
#include "wsm/host_proxy.hpp"
#include "wsm/share_policy.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace wsm::runtime {

struct GuestSetupFiles {
    std::string setup;       // wsmac-guest-setup.sh
    std::string wsmacpath;   // wsmacpath.sh
    std::string interop;     // wsmac-interop.sh
    std::string boot;        // wsmac-boot.sh
    std::string plist;       // com.wsmac.boot.plist
    std::string git_credential;   // git-credential-wsmac.sh (P4 E3)
    std::string sim;              // wsmac-sim.sh (P7-A)
};

// Reads the files from the agent folder (asset_dir()/guest/agent); nullopt if one is missing or
// agent_dir is empty (no staged assets).
std::optional<GuestSetupFiles> load_guest_setup_files(const std::filesystem::path& agent_dir);

// The stdin for "/bin/sh -s": variables, one function per payload, then the script. Throws
// std::invalid_argument for a share name that is not one plain path segment, a share root with a
// line break, a token that is not 32 lowercase hex, or a
// payload line that would end its heredoc. proxy becomes WSMAC_PROXY_HTTP, _HTTPS, _BYPASS (comma
// list) and _PAC for the system proxy ("" each when there is none). git_credentials becomes
// WSMAC_GIT_CREDENTIALS: the guest's Git credential helper and its ~/.gitconfig block (P4 E3).
// passwordless_sudo becomes WSMAC_PASSWORDLESS_SUDO: wsm's /etc/sudoers.d/wsm ([user] passwordlessSudo).
std::string guest_setup_stdin(const GuestSetupFiles& files, const std::vector<Share>& shares, bool append_path,
                              const std::string& token, uint16_t api_port, const std::string& version,
                              const HostProxy& proxy = {}, bool git_credentials = false,
                              bool passwordless_sudo = true);

// guest_exec(g, "/bin/sh -s", timeout_ms, nullptr, &stdin_text): the exit code, or -1 when ssh
// could not start or timeout_ms passed (ssh is then killed).
// spawn: a tracked spawner (WindowStreamer, P3 W2), else detail::spawn_ssh. output: when given, gets
// stdout and stderr (ssh's own errors too), up to kMaxGuestOutput.
int run_guest_setup(const GuestSsh& g, const std::string& stdin_text, int timeout_ms = 60000, const GuestSpawn* spawn = nullptr,
                    std::string* output = nullptr);

// Security review DI1: whole guest output the window streamer keeps (a command's result, the
// window list) stops at this many bytes.
inline constexpr size_t kMaxGuestOutput = 4 * 1024 * 1024;

// Appends data to buf up to kMaxGuestOutput; false when some of it did not fit.
inline bool append_guest_output(std::string& buf, std::string_view data) {
    const size_t room = buf.size() < kMaxGuestOutput ? kMaxGuestOutput - buf.size() : 0;
    buf.append(data.substr(0, room));
    return data.size() <= room;
}

// run_guest_setup for a script whose output matters (P2 devtools, keychain): guest_exec_lines, so each
// stdout or stderr line (CR removed, cut at kMaxGuestLine) goes to on_line as it arrives, on the
// calling thread. Same exit codes as run_guest_setup, except kGuestScriptTimedOut when timeout_ms ran
// out and ssh was killed (L-405).
inline constexpr int kGuestScriptTimedOut = 258;   // above 255, so no ssh or remote exit code
int run_guest_script(const GuestSsh& g, const std::string& stdin_text, uint32_t timeout_ms,
                     const std::function<void(const std::string&)>& on_line);

} // namespace wsm::runtime
