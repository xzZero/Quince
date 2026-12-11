#pragma once
// WSMac's guest helpers (P2 C2): wsmac-guest-setup.sh with its payloads (wsmacpath, wsmac-sim, the interop
// shim, the boot hook and its LaunchDaemon) goes to "ssh ... /bin/sh -s" on stdin, together with
// the share table and the interop token. Nothing secret is in a command line or a file copy.
#include "wsm/guest_ssh.hpp"
#include "wsm/host_proxy.hpp"
#include "wsm/share_policy.hpp"

#include <windows.h>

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

// Reads the files from the agent folder (<root>\src\wsm-guest\agent); nullopt if one is missing.
std::optional<GuestSetupFiles> load_guest_setup_files(const std::filesystem::path& agent_dir);

// The stdin for "/bin/sh -s": variables, one function per payload, then the script. Throws
// std::invalid_argument for a share name that is not one plain path segment, a token that is not 32 lowercase hex, or a
// payload line that would end its heredoc. proxy becomes WSMAC_PROXY_HTTP, _HTTPS, _BYPASS (comma
// list) and _PAC for the system proxy ("" each when there is none). git_credentials becomes
// WSMAC_GIT_CREDENTIALS: the guest's Git credential helper and its ~/.gitconfig block (P4 E3).
std::string guest_setup_stdin(const GuestSetupFiles& files, const std::vector<Share>& shares, bool append_path,
                              const std::string& token, uint16_t api_port, const std::string& version,
                              const HostProxy& proxy = {}, bool git_credentials = false);

// Runs ssh -T <guest options> -- wsm@127.0.0.1 "/bin/sh -s" with stdin_text on stdin. Returns the
// exit code; -1 when ssh could not start; 255 after timeout_ms (ssh is then killed).
int run_guest_setup(const GuestSsh& g, const std::string& stdin_text, DWORD timeout_ms = 60000);

// Security review I1: a guest output line is kept to this many bytes; the rest of it is dropped,
// so a guest that never sends a newline cannot grow wsmacd's memory.
inline constexpr size_t kMaxGuestLine = 64 * 1024;

// Security review DI1: whole guest output the window streamer keeps (a command's result, the
// window list) stops at this many bytes.
inline constexpr size_t kMaxGuestOutput = 4 * 1024 * 1024;

// Appends data to buf up to kMaxGuestOutput; false when some of it did not fit.
inline bool append_guest_output(std::string& buf, std::string_view data) {
    const size_t room = buf.size() < kMaxGuestOutput ? kMaxGuestOutput - buf.size() : 0;
    buf.append(data.substr(0, room));
    return data.size() <= room;
}

// Splits guest output into lines without CR, each cut at kMaxGuestLine bytes.
class GuestLines {
public:
    explicit GuestLines(std::function<void(const std::string&)> on_line) : on_line_(std::move(on_line)) {}
    void feed(std::string_view data) {
        for (;;) {
            const size_t nl = data.find('\n');
            const std::string_view part = data.substr(0, nl);
            if (pending_.size() < kMaxGuestLine) pending_.append(part.substr(0, kMaxGuestLine - pending_.size()));
            if (nl == std::string_view::npos) return;
            emit();
            data.remove_prefix(nl + 1);
        }
    }
    // The last line, if it had no newline.
    void finish() {
        std::erase(pending_, '\r');
        if (!pending_.empty()) emit();
    }

private:
    void emit() {
        std::erase(pending_, '\r');
        on_line_(pending_);
        pending_.clear();
    }
    std::function<void(const std::string&)> on_line_;
    std::string pending_;
};

// The same, for a script whose output matters (P4 devtools): each stdout line (CR removed) goes to
// on_line as it arrives (cut at kMaxGuestLine), on the calling thread. Same exit codes as run_guest_setup,
// except kGuestScriptTimedOut when timeout_ms ran out and ssh was killed.
inline constexpr int kGuestScriptTimedOut = 258;   // above 255, so no ssh or remote exit code
int run_guest_script(const GuestSsh& g, const std::string& stdin_text, DWORD timeout_ms,
                     const std::function<void(const std::string&)>& on_line);

} // namespace wsm::runtime
