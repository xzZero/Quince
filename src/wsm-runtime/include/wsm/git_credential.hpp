#pragma once
// P4 E3: Git credential sharing, opt-in ([interop] gitCredentials, off by default). The guest's
// git-credential-wsmac helper asks quinced, and quinced asks the host's git (and so its credential
// helpers) through "git credential fill|approve|reject" (POSIX port: P2 D1, R1). A credential passes only on
// git's stdin and stdout and in the guest-token HTTP exchange: never in a command line, a log or
// a file.
#include "wsm/share_policy.hpp"

#include <cstdint>
#include <algorithm>
#include <filesystem>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace wsm::runtime {

// The git credential verb for the guest helper's op: get, store, erase; nullptr for any other.
inline const char* git_credential_verb(std::string_view op) {
    if (op == "get") return "fill";
    if (op == "store") return "approve";
    if (op == "erase") return "reject";
    return nullptr;
}

// The stdin for "git credential <verb>" (index 0), or why the input is refused (index 1). Lines are
// key=value; only protocol, host, path, username, and password for store and erase, are kept
// (other keys are dropped). protocol must be https and host non-empty; no control character but
// the line ends; at most 8 KiB. A blank line ends the input, as in git's protocol.
inline std::variant<std::string, std::string> git_credential_input(std::string_view op, std::string_view text) {
    using R = std::variant<std::string, std::string>;
    const auto refuse = [](const char* why) { return R(std::in_place_index<1>, why); };
    if (!git_credential_verb(op)) return refuse("Unknown credential operation.");
    if (text.size() > 8192) return refuse("The credential request is too long.");
    if (std::any_of(text.begin(), text.end(), [](unsigned char c) { return (c < 32 && c != '\n') || c == 127; }))
        return refuse("The credential request has a control character.");
    std::string out;
    bool https = false, host = false;
    for (size_t at = 0; at < text.size();) {
        const size_t nl = std::min(text.find('\n', at), text.size());
        const std::string_view line = text.substr(at, nl - at);
        at = nl + 1;
        if (line.empty()) break;
        const size_t eq = line.find('=');
        if (eq == std::string_view::npos) return refuse("The credential request has a line without '='.");
        const std::string_view key = line.substr(0, eq), value = line.substr(eq + 1);
        if (key == "protocol") {
            if (value != "https") return refuse("Only https credentials are shared.");
            if (https) return refuse("The credential request has two protocol lines.");
            https = true;
        } else if (key == "host") {
            if (value.empty()) return refuse("The credential request has no host.");
            // git uses the last host line; the allow-list check reads the first: allow only one.
            if (host) return refuse("The credential request has two host lines.");
            host = true;
        } else if (key == "password") {
            if (op == "get") return refuse("A credential request may not send a password.");
        } else if (key != "path" && key != "username") {
            continue;
        }
        out.append(line).push_back('\n');
    }
    if (!https || !host) return refuse("The credential request needs protocol=https and a host.");
    return R(std::in_place_index<0>, std::move(out));
}

// The host= value of a checked request, for the log line (op, host and exit code only).
inline std::string git_credential_host(std::string_view cleaned) {
    for (size_t at = 0; at < cleaned.size();) {
        const size_t nl = std::min(cleaned.find('\n', at), cleaned.size());
        const std::string_view line = cleaned.substr(at, nl - at);
        if (line.substr(0, 5) == "host=") return std::string(line.substr(5));
        at = nl + 1;
    }
    return {};
}

// Security review M1: whether host (a request's host= value, with any :port) is on the
// interop.gitCredentialHosts list (lower case, exact). An empty list allows nothing.
inline bool git_credential_host_allowed(std::string_view host, const std::vector<std::string>& allowed) {
    std::string lower(host);
    std::transform(lower.begin(), lower.end(), lower.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? char(c | 0x20) : c; });
    return !lower.empty() && std::find(allowed.begin(), allowed.end(), lower) != allowed.end();
}

// Security review M1: the lines of git's answer the guest gets: username, password and
// password_expiry_utc. Any other field a helper returns (a refresh token, an auth type) stays on
// the host.
inline std::string git_credential_output(std::string_view text) {
    std::string out;
    for (size_t at = 0; at < text.size();) {
        const size_t nl = std::min(text.find('\n', at), text.size());
        const std::string_view line = text.substr(at, nl - at);
        at = nl + 1;
        const std::string_view key = line.substr(0, line.find('='));
        if (key.size() < line.size() && (key == "username" || key == "password" || key == "password_expiry_utc"))
            out.append(line).push_back('\n');
    }
    return out;
}

// /usr/bin/git when it exists and trusted_binary holds (root-owned up to "/", outside every share),
// else empty. Never PATH.
std::filesystem::path host_git_exe(const std::vector<Share>& shares);

// Runs "<git> credential <verb>" (an argv, no shell) with input on stdin and GIT_TERMINAL_PROMPT=0,
// in its own process group (spawn_owned), started in work_dir (made with ensure_private_dir) with
// no repository search above it (GIT_CEILING_DIRECTORIES); its stdout (at most 64 KiB) goes to
// output; stderr to /dev/null. Returns git's exit code, -1 when it could not start or its input was not all
// written, 255 after timeout_ms (git and everything in its group are then killed, and output is
// empty). Never logs: the input and output hold the credential.
int run_git_credential(const std::filesystem::path& git, const char* verb, const std::string& input, std::string& output,
                       uint32_t timeout_ms, const std::filesystem::path& work_dir);

} // namespace wsm::runtime
