#include "wsm/guest_setup.hpp"

#include "wsm/guest_app_path.hpp"
#include "wsm/guest_paths.hpp"
#include "wsm/port_forwarder.hpp"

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

} // namespace

std::optional<GuestSetupFiles> load_guest_setup_files(const std::filesystem::path& agent_dir) {
    GuestSetupFiles f;
    const std::pair<std::string*, const char*> parts[] = {{&f.setup, "wsmac-guest-setup.sh"}, {&f.wsmacpath, "wsmacpath.sh"},
                                                          {&f.interop, "wsmac-interop.sh"}, {&f.boot, "wsmac-boot.sh"},
                                                          {&f.plist, "com.wsmac.boot.plist"}};
    for (const auto& [text, name] : parts) {
        auto t = read_text(agent_dir / name);
        if (!t) return std::nullopt;
        *text = std::move(*t);
    }
    return f;
}

std::string guest_setup_stdin(const GuestSetupFiles& files, const std::vector<Share>& shares, bool append_path,
                              const std::string& token, uint16_t api_port, const std::string& version,
                              const HostProxy& proxy) {
    for (const auto& s : shares) {
        // One plain path segment: it becomes /Volumes/<name> and a line of the share table.
        const bool control = std::any_of(s.name.begin(), s.name.end(), [](unsigned char c) { return c < 32 || c == 127; });
        if (s.name.empty() || s.name == "." || s.name == ".." || s.name.find('/') != std::string::npos || control)
            throw std::invalid_argument("share name must be one plain path segment");
    }
    const std::string table = share_table(shares);
    if (std::count(table.begin(), table.end(), '\n') != static_cast<std::ptrdiff_t>(shares.size()))
        throw std::invalid_argument("share root is not valid UTF-8");
    if (token.size() != 32 || token.find_first_not_of("0123456789abcdef") != std::string::npos)
        throw std::invalid_argument("interop token must be 32 lowercase hex");
    std::string out = "WSMAC_SHARES=" + guest_shell_quote(table) + "\nWSMAC_APPEND_PATH=" +
                      guest_shell_quote(append_path ? "true" : "false") + "\nWSMAC_TOKEN=" + guest_shell_quote(token) +
                      "\nWSMAC_API_PORT=" + guest_shell_quote(std::to_string(api_port)) +
                      "\nWSMAC_VERSION=" + guest_shell_quote(version) + "\n";
    // Values come from parse_host_proxy (no quote, space or control character); quoted anyway.
    std::string bypass;
    for (const auto& b : proxy.bypass) bypass += (bypass.empty() ? "" : ",") + b;
    out += "WSMAC_PROXY_HTTP=" + guest_shell_quote(proxy.http) + "\nWSMAC_PROXY_HTTPS=" + guest_shell_quote(proxy.https) +
           "\nWSMAC_PROXY_BYPASS=" + guest_shell_quote(proxy.empty() ? "" : bypass) +
           "\nWSMAC_PROXY_PAC=" + guest_shell_quote(proxy.pac_url) + "\n";
    out += payload_function("wsmac_payload_wsmacpath", files.wsmacpath);
    out += payload_function("wsmac_payload_interop", files.interop);
    out += payload_function("wsmac_payload_boot", files.boot);
    out += payload_function("wsmac_payload_plist", files.plist);
    return out + files.setup;
}

int run_guest_setup(const GuestSsh& g, const std::string& stdin_text, DWORD timeout_ms) {
    std::vector<std::wstring> argv = {g.ssh_exe.wstring(), L"-T"};
    for (auto& o : guest_ssh_options(g)) argv.push_back(std::move(o));
    argv.insert(argv.end(), {L"--", L"wsm@127.0.0.1", L"/bin/sh -s"});
    HANDLE in = nullptr;
    HANDLE process = spawn_owned_ssh_stdin(argv, &in);
    if (!process) return -1;
    DWORD written = 0;
    const bool sent = WriteFile(in, stdin_text.data(), static_cast<DWORD>(stdin_text.size()), &written, nullptr) &&
                      written == stdin_text.size();
    CloseHandle(in);   // EOF: sh -s ends after the script
    DWORD code = 255;
    if (WaitForSingleObject(process, timeout_ms) == WAIT_OBJECT_0) GetExitCodeProcess(process, &code);
    else { TerminateProcess(process, 255); WaitForSingleObject(process, 2000); }
    CloseHandle(process);
    return sent ? static_cast<int>(code) : -1;
}

} // namespace wsm::runtime
