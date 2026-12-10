#pragma once
// WSMac's guest helpers (P2 C2): wsmac-guest-setup.sh with its payloads (wsmacpath, the interop
// shim, the boot hook and its LaunchDaemon) goes to "ssh ... /bin/sh -s" on stdin, together with
// the share table and the interop token. Nothing secret is in a command line or a file copy.
#include "wsm/guest_ssh.hpp"
#include "wsm/host_proxy.hpp"
#include "wsm/share_policy.hpp"

#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace wsm::runtime {

struct GuestSetupFiles {
    std::string setup;       // wsmac-guest-setup.sh
    std::string wsmacpath;   // wsmacpath.sh
    std::string interop;     // wsmac-interop.sh
    std::string boot;        // wsmac-boot.sh
    std::string plist;       // com.wsmac.boot.plist
};

// Reads the files from the agent folder (<root>\src\wsm-guest\agent); nullopt if one is missing.
std::optional<GuestSetupFiles> load_guest_setup_files(const std::filesystem::path& agent_dir);

// The stdin for "/bin/sh -s": variables, one function per payload, then the script. Throws
// std::invalid_argument for a share name that is not one plain path segment, a token that is not 32 lowercase hex, or a
// payload line that would end its heredoc. proxy becomes WSMAC_PROXY_HTTP, _HTTPS, _BYPASS (comma
// list) and _PAC for the system proxy ("" each when there is none).
std::string guest_setup_stdin(const GuestSetupFiles& files, const std::vector<Share>& shares, bool append_path,
                              const std::string& token, uint16_t api_port, const std::string& version,
                              const HostProxy& proxy = {});

// Runs ssh -T <guest options> -- wsm@127.0.0.1 "/bin/sh -s" with stdin_text on stdin. Returns the
// exit code; -1 when ssh could not start; 255 after timeout_ms (ssh is then killed).
int run_guest_setup(const GuestSsh& g, const std::string& stdin_text, DWORD timeout_ms = 60000);

} // namespace wsm::runtime
