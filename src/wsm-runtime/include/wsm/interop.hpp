#pragma once
// Guest-to-Linux interop (P2 D1): the guest asks quinced to start an allowlisted host program
// (xdg-open, code) with plain flags and paths in a share. plan_interop is pure; with trusted_binary
// right before each launch it is the whole security boundary for what runs. Never a shell: every
// launch is an argv.
#include "wsm/child_processes.hpp"
#include "wsm/guest_paths.hpp"
#include "wsm/share_policy.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <climits>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace wsm::runtime {

struct InteropRule {
    std::string name;                         // what the guest types: "xdg-open" | "code"
    std::string exe;                          // absolute path; checked by trusted_binary right before launch
    std::vector<std::string> allowed_flags;   // exact matches only
    bool show_folder = false;                 // xdg-open: exactly one folder, shown, never "opened"
};
struct InteropPlan {
    const InteropRule* rule;                  // into the rules given to plan_interop
    std::vector<std::string> args;            // real host paths and allowed flags
};

namespace interop_detail {

// p is root or below it, by component (both absolute, no "." or "..": realpath results).
inline bool inside(const std::filesystem::path& p, const std::filesystem::path& root) {
    return std::mismatch(root.begin(), root.end(), p.begin(), p.end()).first == root.end();
}

// Drops "." segments; guest_to_host refuses ".." itself.
inline std::string drop_dots(const std::string& guest) {
    std::string normal;
    size_t at = 0;
    while (at <= guest.size()) {
        size_t end = guest.find('/', at);
        if (end == std::string::npos) end = guest.size();
        const std::string seg = guest.substr(at, end - at);
        if (seg != ".") normal += (at ? "/" : "") + seg;
        at = end + 1;
    }
    return normal;
}

inline std::optional<std::string> realpath_of(const std::string& p) {
    char buf[PATH_MAX];
    if (!::realpath(p.c_str(), buf)) return std::nullopt;
    return std::string(buf);
}

} // namespace interop_detail

// argv[0] names a rule exactly; at most 8 arguments. Every other argument is an allowed flag or a
// guest path in a share (shares: empty while sharing is off); relative paths resolve against
// guest_cwd, which must map then. real_path(mapped) must exist inside real_path(its share root), so
// a symlink anywhere in the path that leaves the share fails. After "-g", trailing ":<line>[:<col>]"
// is split off before the check and put back after. show_folder rules take exactly one directory.
inline std::variant<InteropPlan, std::string> plan_interop(
    const std::vector<std::string>& argv, const std::string& guest_cwd, const std::vector<InteropRule>& allow,
    const std::vector<Share>& shares, const std::function<std::optional<std::string>(const std::string&)>& real_path,
    const std::function<bool(const std::string&)>& is_directory) {
    using interop_detail::drop_dots;
    if (argv.empty()) return std::string("no command");
    const auto rule = std::find_if(allow.begin(), allow.end(), [&](const InteropRule& r) { return r.name == argv[0]; });
    if (rule == allow.end()) return argv[0] + ": not an allowed Linux program";
    if (argv.size() > 9) return rule->name + ": at most 8 arguments";

    // A guest path -> its real host path, inside the share it maps through, or nothing.
    const auto host = [&](const std::string& guest) -> std::optional<std::string> {
        const std::string g = drop_dots(guest);
        for (const auto& s : shares) {
            const auto mapped = guest_to_host({s}, g);   // only the share of that name maps
            if (!mapped) continue;
            const auto rp = real_path(*mapped);
            const auto rroot = real_path(s.root.string());
            if (!rp || !rroot || !interop_detail::inside(*rp, *rroot)) return std::nullopt;
            return rp;
        }
        return std::nullopt;
    };
    const bool cwd_maps = !guest_cwd.empty() && guest_to_host(shares, drop_dots(guest_cwd)).has_value();

    InteropPlan plan{&*rule, {}};
    bool goto_line = false;
    for (size_t i = 1; i < argv.size(); ++i) {
        const std::string& a = argv[i];
        if (std::find(rule->allowed_flags.begin(), rule->allowed_flags.end(), a) != rule->allowed_flags.end()) {
            plan.args.push_back(a);
            goto_line = goto_line || a == "-g";
            continue;
        }
        if (a.empty() || a[0] == '-') return a + ": option not allowed for " + rule->name;
        std::string path = a, suffix;
        for (int group = 0; goto_line && group < 2; ++group) {   // code -g <path>:<line>[:<col>]
            const size_t colon = path.rfind(':');
            if (colon == std::string::npos || colon == 0 || colon + 1 == path.size() ||
                path.find_first_not_of("0123456789", colon + 1) != std::string::npos)
                break;
            suffix = path.substr(colon) + suffix;
            path.resize(colon);
        }
        std::optional<std::string> real;
        if (path[0] == '/' || path[0] == '~') real = host(path);
        else if (cwd_maps) real = host(guest_cwd + "/" + path);
        if (!real) return a + ": not a path in a shared folder";
        if (rule->show_folder && !is_directory(*real)) return a + ": " + rule->name + " opens folders only";
        plan.args.push_back(*real + suffix);
    }
    if (rule->show_folder && plan.args.size() != 1) return rule->name + " opens exactly one folder";
    return plan;
}

// realpath(path) and every parent directory, and every parent of path as given (which holds a
// link that names the file), are owned by uid 0 and not group- or other-writable; the file is a
// regular file, and none of them lies under a share root. Every parent being root-owned,
// swapping the binary or re-pointing the link between this check and the launch needs root.
// path must be absolute and hold no ".." segment (lexically_normal would drop it without following
// links); the rule programs, gdbus and systemd-run are fixed paths and must stay constants.
inline bool trusted_binary(const std::string& path, const std::vector<Share>& shares) {
    for (const auto& part : std::filesystem::path(path))
        if (part == "..") return false;
    const auto real = interop_detail::realpath_of(path);
    if (!real) return false;
    struct stat st{};
    if (::stat(real->c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return false;
    const auto root_owned_up = [&st](std::filesystem::path p) {
        for (;; p = p.parent_path()) {
            if (::stat(p.c_str(), &st) != 0 || st.st_uid != 0 || (st.st_mode & (S_IWGRP | S_IWOTH))) return false;
            if (p == p.parent_path()) return true;
        }
    };
    if (!root_owned_up(*real) || !root_owned_up(std::filesystem::path(path).lexically_normal().parent_path())) return false;
    for (const auto& s : shares) {
        const auto root = interop_detail::realpath_of(s.root.string());
        if (interop_detail::inside(*real, root ? std::filesystem::path(*root) : s.root.lexically_normal())) return false;
    }
    return true;
}

// xdg-open: /usr/bin/xdg-open, shows one folder. code: the first of /usr/share/code/bin/code and
// /snap/bin/code that is a regular file (links followed). Never PATH: the guest can write into shares.
inline std::vector<InteropRule> default_interop_rules() {
    std::vector<InteropRule> rules = {{"xdg-open", "/usr/bin/xdg-open", {}, true}};
    for (const char* exe : {"/usr/share/code/bin/code", "/snap/bin/code"}) {
        struct stat st{};
        if (::stat(exe, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        rules.push_back({"code", exe, {"-n", "-r", "-g"}, false});
        break;
    }
    return rules;
}

// "file://" + the path, percent-encoded; only [A-Za-z0-9/._~-] stay raw (so never a quote).
inline std::string file_uri(const std::string& host_path) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out = "file://";
    for (const unsigned char c : host_path) {
        if (std::isalnum(c) || c == '/' || c == '.' || c == '_' || c == '~' || c == '-') out += static_cast<char>(c);
        else out += {'%', kHex[c >> 4], kHex[c & 15]};
    }
    return out;
}

// Shows the folder in the file manager over D-Bus; it cannot run a file.
inline std::vector<std::string> show_folder_argv(const std::string& host_dir) {
    return {"/usr/bin/gdbus", "call", "--session", "--dest", "org.freedesktop.FileManager1",
            "--object-path", "/org/freedesktop/FileManager1", "--method", "org.freedesktop.FileManager1.ShowFolders",
            "['" + file_uri(host_dir) + "']", "''"};
}

// The app in its own transient unit, out of quinced's cgroup, in the user manager's environment.
inline std::vector<std::string> systemd_run_argv(const std::vector<std::string>& cmd) {
    std::vector<std::string> argv = {"/usr/bin/systemd-run", "--user", "--collect", "--quiet", "--"};
    argv.insert(argv.end(), cmd.begin(), cmd.end());
    return argv;
}

// spawn_owned + wait_owned (5 s, F-19), stdout and stderr to /dev/null. The exit code, or -1 when
// it could not start or timed out (then killed). Called on the thread that waits, so PDEATHSIG
// cannot fire early.
inline int run_owned_wait(const std::vector<std::string>& argv) {
    const int null_fd = ::open("/dev/null", O_WRONLY | O_CLOEXEC);
    SpawnOptions o;
    o.stdio = {-1, null_fd, null_fd};
    const pid_t pid = spawn_owned(argv, o);
    if (null_fd >= 0) ::close(null_fd);
    if (pid < 0) return -1;
    const auto rc = wait_owned(pid, std::chrono::seconds(5));
    if (!rc) {
        kill_owned(pid, std::chrono::milliseconds(200));
        return -1;
    }
    return *rc;
}

// run_owned_wait, but -1 without starting anything unless trusted_binary(argv[0]): gdbus and
// systemd-run get the same check as the rule's program.
inline int run_trusted_wait(const std::vector<std::string>& argv, const std::vector<Share>& shares) {
    return !argv.empty() && trusted_binary(argv[0], shares) ? run_owned_wait(argv) : -1;
}

// run_wait(systemd_run_argv(cmd)) == 0, else detached(cmd) != -1 (no user bus). run_wait has no
// default: the route passes run_trusted_wait, so no caller skips the systemd-run trust check.
inline bool launch_app(const std::vector<std::string>& cmd,
                       const std::function<int(const std::vector<std::string>&)>& run_wait,
                       const std::function<pid_t(const std::vector<std::string>&)>& detached =
                           [](const std::vector<std::string>& a) { return spawn_detached(a); }) {
    return run_wait(systemd_run_argv(cmd)) == 0 || detached(cmd) != -1;
}

// The route's launch: "" when started, else the error for the reply. A folder is shown over D-Bus;
// without FileManager1 it falls back to xdg-open <dir> (L-202: the guest can swap the folder for a
// file before that). Only the spawn_detached fallback inherits quinced's own environment, so only
// it needs WAYLAND_DISPLAY or DISPLAY. A path's check-to-launch window (L-203 for code): the guest
// can swap a checked file for another one in the share, but never for a symlink out of it, since
// WebDAV cannot make a symlink and refuses to follow one (P1 E1, symlink_escape_refused_all_methods).
inline std::string launch_interop(const InteropPlan& p, const std::vector<Share>& shares) {
    const auto run_wait = [&shares](const std::vector<std::string>& a) { return run_trusted_wait(a, shares); };
    std::vector<std::string> cmd = {p.rule->exe};
    if (p.rule->show_folder && run_wait(show_folder_argv(p.args.at(0))) == 0) return {};
    cmd.insert(cmd.end(), p.args.begin(), p.args.end());
    if (!trusted_binary(p.rule->exe, shares)) return p.rule->name + ": " + p.rule->exe + " is not a trusted program";
    bool no_display = false;
    const bool started = launch_app(cmd, run_wait, [&no_display](const std::vector<std::string>& a) -> pid_t {
        if (!std::getenv("WAYLAND_DISPLAY") && !std::getenv("DISPLAY")) {
            no_display = true;
            return -1;
        }
        return spawn_detached(a);
    });
    if (started) return {};
    return no_display ? "no graphical session" : "could not start " + p.rule->name;
}

// A base64 JSON string from the guest, decoded; nullopt when it is not a string, not padded
// base64 or holds a NUL byte.
inline std::optional<std::string> decode_interop_base64(const nlohmann::json& v) {
    if (!v.is_string()) return std::nullopt;
    const std::string& in = v.get_ref<const std::string&>();
    if (in.size() % 4) return std::nullopt;
    const auto value = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    std::string out;
    for (size_t i = 0; i < in.size(); i += 4) {
        const bool last = i + 4 == in.size();
        const int pad = last ? (in[i + 3] == '=') + (in[i + 2] == '=' && in[i + 3] == '=') : 0;
        unsigned bits = 0;
        for (int k = 0; k < 4; ++k) {
            const int d = k >= 4 - pad ? 0 : value(in[i + k]);
            if (d < 0) return std::nullopt;
            bits = (bits << 6) | static_cast<unsigned>(d);
        }
        out += static_cast<char>(bits >> 16);
        if (pad < 2) out += static_cast<char>((bits >> 8) & 0xff);
        if (pad < 1) out += static_cast<char>(bits & 0xff);
    }
    if (out.find('\0') != std::string::npos) return std::nullopt;
    return out;
}

// {"cwd":"<base64>","argv":["<base64>",...]} -> (cwd, argv). Base64 keeps the guest shim free of
// JSON escaping. nullopt on any malformed field.
inline std::optional<std::pair<std::string, std::vector<std::string>>> decode_interop_body(const nlohmann::json& body) {
    const auto& b64 = decode_interop_base64;
    if (!body.is_object() || !body.contains("cwd") || !body.contains("argv") || !body["argv"].is_array()) return std::nullopt;
    auto cwd = b64(body["cwd"]);
    if (!cwd) return std::nullopt;
    std::vector<std::string> argv;
    for (const auto& a : body["argv"]) {
        auto s = b64(a);
        if (!s) return std::nullopt;
        argv.push_back(std::move(*s));
    }
    return std::make_pair(std::move(*cwd), std::move(argv));
}

} // namespace wsm::runtime
