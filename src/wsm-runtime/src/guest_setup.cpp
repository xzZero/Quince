#include "wsm/guest_setup.hpp"

#include "wsm/guest_app_path.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <stdexcept>

namespace wsm::runtime {
namespace {

constexpr const char* kPayloadEnd = "WSMAC_PAYLOAD_END";

// The file's text with CR removed (a CRLF checkout must not reach sh), or nullopt.
std::optional<std::string> read_text(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return std::nullopt;
    std::string text, raw(std::istreambuf_iterator<char>(in), {});
    for (char c : raw)
        if (c != '\r') text += c;
    if (!text.empty() && text.back() != '\n') text += '\n';
    return text;
}

std::string payload_function(const char* name, const std::string& body) {
    if (body.find(std::string("\n") + kPayloadEnd + "\n") != std::string::npos || body.rfind(std::string(kPayloadEnd) + "\n", 0) == 0)
        throw std::invalid_argument(std::string(name) + ": payload contains its end marker");
    return std::string(name) + "() {\ncat <<'" + kPayloadEnd + "'\n" + body + kPayloadEnd + "\n}\n";
}

// "name<TAB>root" lines, the table wsmacpath.sh reads (/usr/local/wsmac/shares). A share whose
// name or root would break a line is skipped (guest_setup_stdin then refuses the whole table).
// shortcut: guest_paths.hpp's share_table, kept here until P2 ports guest_paths.hpp; P2 deletes this copy.
std::string share_table(const std::vector<Share>& shares) {
    std::string out;
    for (const auto& s : shares)
        if (s.name.find_first_of("\t\n\r/") == std::string::npos && s.root.string().find_first_of("\n\r") == std::string::npos)
            out += s.name + "\t" + s.root.string() + "\n";
    return out;
}

} // namespace

std::optional<GuestSetupFiles> load_guest_setup_files(const std::filesystem::path& agent_dir) {
    if (agent_dir.empty()) return std::nullopt;
    GuestSetupFiles f;
    const std::pair<std::string*, const char*> parts[] = {{&f.setup, "wsmac-guest-setup.sh"}, {&f.wsmacpath, "wsmacpath.sh"},
                                                          {&f.interop, "wsmac-interop.sh"}, {&f.boot, "wsmac-boot.sh"},
                                                          {&f.plist, "com.wsmac.boot.plist"},
                                                          {&f.git_credential, "git-credential-wsmac.sh"},
                                                          {&f.sim, "wsmac-sim.sh"}};
    for (const auto& [text, name] : parts) {
        auto t = read_text(agent_dir / name);
        if (!t) return std::nullopt;
        *text = std::move(*t);
    }
    return f;
}

std::string guest_setup_stdin(const GuestSetupFiles& files, const std::vector<Share>& shares, bool append_path,
                              const std::string& token, uint16_t api_port, const std::string& version,
                              const HostProxy& proxy, bool git_credentials) {
    for (const auto& s : shares) {
        // One plain path segment: it becomes /Volumes/<name> and a line of the share table.
        const bool control = std::any_of(s.name.begin(), s.name.end(), [](unsigned char c) { return c < 32 || c == 127; });
        if (s.name.empty() || s.name == "." || s.name == ".." || s.name.find('/') != std::string::npos || control)
            throw std::invalid_argument("share name must be one plain path segment");
    }
    const std::string table = share_table(shares);
    if (std::count(table.begin(), table.end(), '\n') != static_cast<std::ptrdiff_t>(shares.size()))
        throw std::invalid_argument("share root has a line break");
    if (token.size() != 32 || token.find_first_not_of("0123456789abcdef") != std::string::npos)
        throw std::invalid_argument("interop token must be 32 lowercase hex");
    std::string out = "WSMAC_SHARES=" + guest_shell_quote(table) + "\nWSMAC_APPEND_PATH=" +
                      guest_shell_quote(append_path ? "true" : "false") + "\nWSMAC_TOKEN=" + guest_shell_quote(token) +
                      "\nWSMAC_API_PORT=" + guest_shell_quote(std::to_string(api_port)) +
                      "\nWSMAC_VERSION=" + guest_shell_quote(version) + "\n";
    // Values come from parse_host_proxy (no quote, space or control character); quoted anyway.
    // 10.0.2.2 (the host as the guest sees it) always first: the WebDAV share URL carries its
    // token, so it must never go to a proxy (A2-7 M1). The script adds macOS's own defaults.
    std::string bypass = "10.0.2.2";
    for (const auto& b : proxy.bypass) bypass += "," + b;
    out += "WSMAC_PROXY_HTTP=" + guest_shell_quote(proxy.http) + "\nWSMAC_PROXY_HTTPS=" + guest_shell_quote(proxy.https) +
           "\nWSMAC_PROXY_BYPASS=" + guest_shell_quote(proxy.empty() ? "" : bypass) +
           "\nWSMAC_PROXY_PAC=" + guest_shell_quote(proxy.pac_url) + "\n";
    out += "WSMAC_GIT_CREDENTIALS=" + guest_shell_quote(git_credentials ? "true" : "false") + "\n";
    out += payload_function("wsmac_payload_wsmacpath", files.wsmacpath);
    out += payload_function("wsmac_payload_sim", files.sim);
    out += payload_function("wsmac_payload_interop", files.interop);
    out += payload_function("wsmac_payload_boot", files.boot);
    out += payload_function("wsmac_payload_plist", files.plist);
    out += payload_function("wsmac_payload_git_credential", files.git_credential);
    return out + files.setup;
}

int run_guest_setup(const GuestSsh& g, const std::string& stdin_text, int timeout_ms) {
    return guest_exec(g, "/bin/sh -s", static_cast<uint32_t>(std::max(timeout_ms, 0)), nullptr, &stdin_text);
}

int run_guest_script(const GuestSsh& g, const std::string& stdin_text, uint32_t timeout_ms,
                     const std::function<void(const std::string&)>& on_line) {
    return guest_exec_lines(g, "/bin/sh -s", timeout_ms, on_line, &stdin_text);
}

} // namespace wsm::runtime
