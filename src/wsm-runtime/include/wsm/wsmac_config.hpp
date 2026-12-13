#pragma once
// Host user config $XDG_CONFIG_HOME/quince/quince.conf (owned by quinced and the CLI). Guest-only keys
// live in the guest's /etc/wsmac.conf, read by wsmac-boot.sh. Unknown keys and bad values give
// a warning and keep the default; the caller logs the warnings.
#include "wsm/host_proxy.hpp"
#include "wsm/ini.hpp"
#include "wsm/keyboard_map.hpp"
#include "wsm/paths.hpp"
#include "wsm/product.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace wsm::runtime {

// Interop rule names that have a built-in rule (Task D1 owns the rules themselves).
inline const std::vector<std::string> kInteropRuleNames = {"xdg-open", "code"};

// One manual port forwarding rule (B-5): host port on Windows to guest port in macOS, through
// QEMU's user network. lan = bound to 0.0.0.0 (other devices can reach it), else 127.0.0.1.
struct PortRule {
    bool udp = false;
    uint16_t host_port = 0;
    uint16_t guest_port = 0;
    bool lan = false;
};
inline constexpr size_t kMaxPortRules = 64;   // each rule is a QEMU listener; keep them bounded

// [experimental] (beta): features not tested on a real VM yet; all off by default. textInput, horizontalScroll,
// fractionalScale and dirtyWindowsOnly are read when Quince connects to the desktop (wsmd.cpp), quietWatcher at
// the next macOS start.
struct Experimental {
    bool text_input = false;         // textInput: typed text follows the Linux layout and IBus (P6 N2a/N2b)
    bool horizontal_scroll = false;  // horizontalScroll: sideways scroll reaches macOS as Shift + scroll (P6 N1b)
    bool quiet_watcher = false;      // quietWatcher: quieter guest window watcher (P5 D2)
    bool fractional_scale = false;   // fractionalScale: GNOME's fractional scale, a sharp pointer at 125-200 % (P6 G2)
    bool dirty_windows_only = false; // dirtyWindowsOnly: crop only the windows QEMU changed (P5 F2)
};

struct WsmacConfig {
    bool automount_enabled = true;             // automount.enabled: C2 letter links
    bool automount_allow_hard_links = false;   // automount.allowHardLinks: L-106, WebDAV serves hard-linked files
    bool interop_enabled = true;               // interop.enabled: D1 answers 403 when false
    bool interop_append_host_path = true;      // interop.appendHostPath: D3
    std::vector<std::string> interop_allow = {"xdg-open", "code"};   // interop.allow
    bool interop_git_credentials = false;      // interop.gitCredentials: P4 E3, the guest may ask the host's Git for credentials
    std::vector<std::string> interop_git_credential_hosts;   // interop.gitCredentialHosts: the only hosts E3 answers for (M1)
    bool network_localhost_forwarding = true;  // network.localhostForwarding: E2
    std::vector<uint16_t> network_exclude_ports;   // network.excludePorts: E1 excluded
    std::vector<PortRule> port_rules;          // ports.rules: B-5 manual rules
    std::string user_default = "wsm";          // user.default: default -u for the CLI
    bool user_passwordless_sudo = true;        // user.passwordlessSudo: wsm's sudo needs no password (guest setup)
    std::string proxy_mode = "auto";           // proxy.mode: auto (follow Windows), manual, off
    std::string proxy_server;                  // proxy.server: manual only, "host:port" or "http=a:1;https=b:2"
    std::string proxy_bypass;                  // proxy.bypass: manual only, host patterns
    uint64_t max_disk_bytes = 2ull << 40;      // resources.maxDiskSize: the largest disk Settings may grow to
    std::string runtime_graphics = "reims-vgpu";   // runtime.graphics: reims-vgpu, or vmware-svga for the CLI-only mode (ruling 11)
    std::string runtime_disk_cache = "writeback";   // runtime.diskCache: writeback (QEMU default) or direct (O_DIRECT, P5 K1); file only
    KeyboardMap keyboard;                      // [keyboard] (KB-1)
    bool scroll_natural = false;               // input.scrollDirection: WSMac B-6, traditional (false) or natural
    bool update_check_daily = true;            // update.check: daily (true) or off; off sends nothing (auto-update, 0.3.0)
    bool update_prerelease = false;            // update.channel: stable (false) or prerelease
    Experimental experimental;                 // [experimental]
    std::vector<std::string> warnings;
};

// The warning for a [keyboard] that leaves no key sending Command; the route refuses such a change.
inline const std::string kKeyboardNoCommand = "keyboard: this mapping leaves no Command key; the preset's keys are used";

namespace wsmac_config_detail {

inline std::vector<std::string> split_list(const std::string& value) {
    std::vector<std::string> items;
    size_t begin = 0;
    while (begin <= value.size()) {
        auto end = value.find(',', begin);
        if (end == std::string::npos) end = value.size();
        const auto item = wsm::core::ini_trim(std::string_view(value).substr(begin, end - begin));
        if (!item.empty()) items.emplace_back(item);
        begin = end + 1;
    }
    return items;
}

// Same rule as the CLI's -u check: ^[a-z_][a-z0-9_-]{0,31}$.
inline bool is_user_name(const std::string& s) {
    if (s.empty() || s.size() > 32 || !((s[0] >= 'a' && s[0] <= 'z') || s[0] == '_')) return false;
    return std::all_of(s.begin(), s.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    });
}

} // namespace wsmac_config_detail

// "tcp:2222:22" or "udp:5000:5000:lan": protocol (lower case), host port, guest port (1-65535),
// and an optional ":lan". Anything else gives nullopt.
inline std::optional<PortRule> parse_port_rule(std::string_view s) {
    std::vector<std::string_view> parts;
    for (size_t begin = 0;;) {
        const auto colon = s.find(':', begin);
        parts.push_back(s.substr(begin, colon == std::string_view::npos ? std::string_view::npos : colon - begin));
        if (colon == std::string_view::npos) break;
        begin = colon + 1;
    }
    if (parts.size() != 3 && !(parts.size() == 4 && parts[3] == "lan")) return std::nullopt;
    if (parts[0] != "tcp" && parts[0] != "udp") return std::nullopt;
    const auto port = [](std::string_view d) -> uint16_t {
        if (d.empty() || d.size() > 5 || !std::all_of(d.begin(), d.end(), [](char c) { return c >= '0' && c <= '9'; })) return 0;
        const long v = std::stol(std::string(d));
        return v <= 65535 ? static_cast<uint16_t>(v) : 0;
    };
    PortRule r{parts[0] == "udp", port(parts[1]), port(parts[2]), parts.size() == 4};
    if (!r.host_port || !r.guest_port) return std::nullopt;
    return r;
}

inline std::string port_rule_text(const PortRule& r) {
    return std::string(r.udp ? "udp:" : "tcp:") + std::to_string(r.host_port) + ":" + std::to_string(r.guest_port) + (r.lan ? ":lan" : "");
}

// The ports.rules value for rules: "tcp:2222:22, udp:5000:5000:lan".
inline std::string format_port_rules(const std::vector<PortRule>& rules) {
    std::string out;
    for (const auto& r : rules) out += (out.empty() ? "" : ", ") + port_rule_text(r);
    return out;
}

// "<n>G" or "<n>T" (GiB, TiB; any case) in bytes; nullopt for anything else or above 2^60 bytes.
inline std::optional<uint64_t> parse_disk_size(std::string_view s) {
    if (s.size() < 2) return std::nullopt;
    const char unit = static_cast<char>(s.back() | 0x20);
    if (unit != 'g' && unit != 't') return std::nullopt;
    uint64_t n = 0;
    for (char c : s.substr(0, s.size() - 1)) {
        if (c < '0' || c > '9' || n > (1ull << 30)) return std::nullopt;
        n = n * 10 + static_cast<uint64_t>(c - '0');
    }
    const unsigned shift = unit == 'g' ? 30 : 40;
    if (n == 0 || n > (1ull << (60 - shift))) return std::nullopt;
    return n << shift;
}

inline WsmacConfig parse_wsmac_config(std::string_view text) {
    using namespace wsmac_config_detail;
    auto ini = wsm::core::parse_ini(text);
    WsmacConfig cfg;
    cfg.warnings = std::move(ini.warnings);
    for (const auto& [key, value] : ini.values) {
        const auto warn = [&](const std::string& why) { cfg.warnings.push_back(key + ": " + why); };
        const auto set_bool = [&](bool& out) {
            if (value == "true") out = true;
            else if (value == "false") out = false;
            else warn("'" + value + "' is not true or false; default kept");
        };
        if (key == "automount.enabled") set_bool(cfg.automount_enabled);
        else if (key == "automount.allowHardLinks") set_bool(cfg.automount_allow_hard_links);
        else if (key == "interop.enabled") set_bool(cfg.interop_enabled);
        else if (key == "interop.appendHostPath") set_bool(cfg.interop_append_host_path);
        else if (key == "interop.gitCredentials") set_bool(cfg.interop_git_credentials);
        else if (key == "network.localhostForwarding") set_bool(cfg.network_localhost_forwarding);
        else if (key == "user.passwordlessSudo") set_bool(cfg.user_passwordless_sudo);
        else if (key == "experimental.textInput") set_bool(cfg.experimental.text_input);
        else if (key == "experimental.horizontalScroll") set_bool(cfg.experimental.horizontal_scroll);
        else if (key == "experimental.quietWatcher") set_bool(cfg.experimental.quiet_watcher);
        else if (key == "experimental.fractionalScale") set_bool(cfg.experimental.fractional_scale);
        else if (key == "experimental.dirtyWindowsOnly") set_bool(cfg.experimental.dirty_windows_only);
        else if (key == "interop.gitCredentialHosts") {
            // Exact host names, lower case, with an optional :port: no wildcard, so a listed name never
            // matches another host.
            cfg.interop_git_credential_hosts.clear();
            for (auto item : split_list(value)) {
                std::transform(item.begin(), item.end(), item.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? char(c | 0x20) : c; });
                const auto colon = item.find(':');
                const std::string name = item.substr(0, colon), port = colon == std::string::npos ? "" : item.substr(colon + 1);
                const bool name_ok = !name.empty() && name.size() <= 253 && name.front() != '.' && name.front() != '-' &&
                    std::all_of(name.begin(), name.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-'; });
                const bool port_ok = colon == std::string::npos ||
                    (!port.empty() && port.size() <= 5 && std::all_of(port.begin(), port.end(), [](char c) { return c >= '0' && c <= '9'; }) &&
                     std::stol(port) >= 1 && std::stol(port) <= 65535);
                if (!name_ok || !port_ok) warn("'" + item + "' is not a host name with an optional :port; ignored");
                else if (std::find(cfg.interop_git_credential_hosts.begin(), cfg.interop_git_credential_hosts.end(), item) ==
                         cfg.interop_git_credential_hosts.end())
                    cfg.interop_git_credential_hosts.push_back(item);
            }
        }
        else if (key == "interop.allow") {
            cfg.interop_allow.clear();
            for (const auto& name : split_list(value)) {
                if (std::find(kInteropRuleNames.begin(), kInteropRuleNames.end(), name) == kInteropRuleNames.end())
                    warn("'" + name + "' has no built-in interop rule; ignored");
                else if (std::find(cfg.interop_allow.begin(), cfg.interop_allow.end(), name) == cfg.interop_allow.end())
                    cfg.interop_allow.push_back(name);
            }
        } else if (key == "network.excludePorts") {
            for (const auto& item : split_list(value)) {
                const bool digits = item.size() <= 5 && std::all_of(item.begin(), item.end(), [](char c) { return c >= '0' && c <= '9'; });
                const long port = digits ? std::stol(item) : 0;
                if (port < 1 || port > 65535) warn("'" + item + "' is not a port 1-65535; ignored");
                else cfg.network_exclude_ports.push_back(static_cast<uint16_t>(port));
            }
        } else if (key == "ports.rules") {
            for (const auto& item : split_list(value)) {
                const auto r = parse_port_rule(item);
                if (!r) { warn("'" + item + "' is not tcp|udp:hostPort:guestPort[:lan] with ports 1-65535; ignored"); continue; }
                if (r->host_port == wsm::product::kApiPort || r->host_port == wsm::product::kWebDavPort) {
                    warn("'" + item + "' uses a port WSMac itself listens on; ignored");
                    continue;
                }
                if (std::any_of(cfg.port_rules.begin(), cfg.port_rules.end(),
                                [&](const PortRule& o) { return o.udp == r->udp && o.host_port == r->host_port; })) {
                    warn("'" + item + "' repeats a host port and protocol; ignored");
                    continue;
                }
                if (cfg.port_rules.size() >= kMaxPortRules) { warn("more than " + std::to_string(kMaxPortRules) + " rules; the rest ignored"); break; }
                cfg.port_rules.push_back(*r);
            }
        } else if (key == "user.default") {
            if (is_user_name(value)) cfg.user_default = value;
            else warn("'" + value + "' is not a valid user name; default kept");
        } else if (key == "proxy.mode") {
            if (value == "auto" || value == "manual" || value == "off") cfg.proxy_mode = value;
            else warn("'" + value + "' is not auto, manual or off; default kept");
        } else if (key == "resources.maxDiskSize") {
            const auto bytes = parse_disk_size(value);
            if (bytes && *bytes >= (64ull << 30) && *bytes <= (64ull << 40)) cfg.max_disk_bytes = *bytes;
            else warn("'" + value + "' is not a size from 64G to 64T; default 2T kept");
        } else if (key == "runtime.graphics") {
            if (value == "reims-vgpu" || value == "vmware-svga") cfg.runtime_graphics = value;
            else warn("'" + value + "' is not reims-vgpu or vmware-svga; reims-vgpu used");
        } else if (key == "runtime.diskCache") {
            if (value == "writeback" || value == "direct") cfg.runtime_disk_cache = value;
            else warn("'" + value + "' is not writeback or direct; writeback used");
        } else if (key == "input.scrollDirection") {
            if (value == "traditional" || value == "natural") cfg.scroll_natural = value == "natural";
            else warn("'" + value + "' is not traditional or natural; default kept");
        } else if (key == "update.check") {
            if (value == "daily" || value == "off") cfg.update_check_daily = value == "daily";
            else warn("'" + value + "' is not daily or off; default kept");
        } else if (key == "update.channel") {
            if (value == "stable" || value == "prerelease") cfg.update_prerelease = value == "prerelease";
            else warn("'" + value + "' is not stable or prerelease; default kept");
        } else if (key == "keyboard.preset") {
            if (value == "pc-style" || value == "mac-style") cfg.keyboard.mac_style = value == "mac-style";
            else warn("'" + value + "' is not pc-style or mac-style; default kept");
        } else if (key == "keyboard.translateShortcuts") {
            set_bool(cfg.keyboard.translate_shortcuts);
        } else if (key == "keyboard.captureSystemKeys") {
            set_bool(cfg.keyboard.capture_system_keys);
        } else if (key.rfind("keyboard.", 0) == 0 && keyboard_key_index(std::string_view(key).substr(9)) >= 0) {
            if (const auto k = mac_key_from_name(value)) cfg.keyboard.keys[keyboard_key_index(std::string_view(key).substr(9))] = *k;
            else warn("'" + value + "' is not command, control, option, capsLock, escape, none or default; default kept");
        } else if (key == "proxy.server" || key == "proxy.bypass") {
            const bool server = key == "proxy.server";
            const auto hp = server ? parse_host_proxy(value, "", "") : parse_host_proxy("", value, "");
            if (!hp.warnings.empty()) warn(hp.warnings.front());
            else if (server && !value.empty() && hp.http.empty() && hp.https.empty()) warn("'" + value + "' names no http or https proxy");
            else (server ? cfg.proxy_server : cfg.proxy_bypass) = value;
        } else {
            warn("unknown key; ignored");
        }
    }
    if (!keyboard_has_command(cfg.keyboard)) {
        cfg.warnings.push_back(kKeyboardNoCommand);
        cfg.keyboard.keys.fill(MacKey::Preset);
    }
    return cfg;
}

// The keys the Manager may change (P6 U3), and whether a change applies at once ("now": read on
// each use) or the next time macOS starts ("next-start": read when the guest connects or reims-ctl starts
// it). interop.allow and the git credential keys are not here: security boundaries, file-only.
struct WsmacSettableKey { const char* key; bool now; };
inline const std::vector<WsmacSettableKey> kWsmacSettableKeys = {
    {"automount.enabled", false},          // guest setup at each share mount
    {"automount.allowHardLinks", true},    // L-106: given to the WebDAV server when saved
    {"interop.enabled", true},             // read per interop request
    {"interop.appendHostPath", false},     // guest setup
    {"network.localhostForwarding", false},// the port watcher's session
    {"network.excludePorts", false},
    {"user.default", true},                // read by each wsmac run
    {"user.passwordlessSudo", false},      // guest setup: /etc/sudoers.d/wsm
    {"proxy.mode", false},                 // wsmac sessions at once; the system proxy at the next start
    {"proxy.server", false},
    {"proxy.bypass", false},
    {"resources.maxDiskSize", true},       // read by each disk resize
    {"runtime.graphics", false},           // G1: reims-ctl's graphics at the next start (round 6 C3)
    {"keyboard.preset", true},             // KB-1: given to the key path when saved
    {"keyboard.leftCtrl", true},
    {"keyboard.rightCtrl", true},
    {"keyboard.leftSuper", true},
    {"keyboard.rightSuper", true},
    {"keyboard.leftAlt", true},
    {"keyboard.rightAlt", true},
    {"keyboard.capsLock", true},
    {"keyboard.translateShortcuts", true},
    {"keyboard.captureSystemKeys", true},
    {"input.scrollDirection", true},       // WSMac B-6: given to the wheel path when saved
    {"update.check", true},                // auto-update: read by each check
    {"update.channel", true},
    {"experimental.textInput", false},     // textInput, horizontalScroll: read when Quince connects to the desktop
    {"experimental.horizontalScroll", false},
    {"experimental.quietWatcher", false},
    {"experimental.fractionalScale", false},   // read when Quince connects to the desktop
    {"experimental.dirtyWindowsOnly", false},  // read when Quince connects to the desktop
};

inline const WsmacSettableKey* find_settable_key(std::string_view key) {
    for (const auto& k : kWsmacSettableKeys)
        if (key == k.key) return &k;
    return nullptr;
}

// Why value cannot be stored under key ("" = it can): an unknown or file-only key, a control
// character (it would break the line), or the parser's own warning for it.
inline std::string wsmac_config_value_error(std::string_view key, std::string_view value) {
    if (key == "interop.allow" || key == "interop.gitCredentials" || key == "interop.gitCredentialHosts" || key == "ports.rules")
        return "file only: this setting cannot be changed here, only in quince.conf";   // security boundaries (ports.rules: its own routes)
    if (!find_settable_key(key)) return "this setting cannot be changed here";
    if (value.size() > 1024) return "value is too long";
    for (unsigned char c : value)
        if (c < 32 || c == 127) return "value has a control character";
    const auto dot = key.find('.');
    const auto cfg = parse_wsmac_config("[" + std::string(key.substr(0, dot)) + "]\n" + std::string(key.substr(dot + 1)) +
                                        " = " + std::string(value) + "\n");
    return cfg.warnings.empty() ? std::string() : cfg.warnings.front();
}

// The text with section.key set to value: every line that holds the key in that section is
// replaced in place; a missing key goes after the section's last non-blank line; a missing
// section is appended. All other bytes stay as they were; new lines use the file's line ends.
inline std::string set_wsmac_config_value(std::string_view text, std::string_view section, std::string_view key,
                                          std::string_view value) {
    using wsm::core::ini_trim;
    if (text.substr(0, 3) == "\xEF\xBB\xBF") text.remove_prefix(3);   // Notepad's BOM would hide the first section
    const std::string eol = text.find("\r\n") != std::string_view::npos ? "\r\n" : "\n";
    const std::string line_text = std::string(key) + " = " + std::string(value);
    std::vector<std::string> lines;   // each with its own line end, if it has one
    for (size_t i = 0; i < text.size();) {
        const auto nl = text.find('\n', i);
        const size_t end = nl == std::string_view::npos ? text.size() : nl + 1;
        lines.emplace_back(text.substr(i, end - i));
        i = end;
    }
    std::string current;
    long last_in_section = -1;
    bool found_section = false, replaced = false;
    for (size_t i = 0; i < lines.size(); ++i) {
        const auto t = ini_trim(std::string_view(lines[i]).substr(0, lines[i].find('\n')));
        if (!t.empty() && t[0] == '[' && t.back() == ']') {
            current = std::string(ini_trim(t.substr(1, t.size() - 2)));
            if (current == section) { found_section = true; last_in_section = static_cast<long>(i); }
            continue;
        }
        if (current != section || t.empty()) continue;
        last_in_section = static_cast<long>(i);
        const auto eq = t.find('=');
        if (t[0] == '#' || t[0] == ';' || eq == std::string_view::npos || ini_trim(t.substr(0, eq)) != key) continue;
        const bool crlf = lines[i].size() >= 2 && lines[i].compare(lines[i].size() - 2, 2, "\r\n") == 0;
        const bool lf = !lines[i].empty() && lines[i].back() == '\n';
        lines[i] = line_text + (crlf ? "\r\n" : lf ? "\n" : "");
        replaced = true;
    }
    if (!replaced) {
        if (found_section) {
            auto& prev = lines[static_cast<size_t>(last_in_section)];
            if (prev.back() != '\n') prev += eol;
            lines.insert(lines.begin() + last_in_section + 1, line_text + eol);
        } else {
            if (!lines.empty() && lines.back().back() != '\n') lines.back() += eol;
            lines.push_back("[" + std::string(section) + "]" + eol);
            lines.push_back(line_text + eol);
        }
    }
    std::string out;
    for (const auto& l : lines) out += l;
    return out;
}

// A missing file gives the defaults.
inline WsmacConfig load_wsmac_config(const std::filesystem::path& path) {
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) return {};
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        WsmacConfig cfg;
        cfg.warnings.push_back("cannot read config file; defaults used");
        return cfg;
    }
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return parse_wsmac_config(text);
}

// $XDG_CONFIG_HOME/quince/quince.conf (~/.config when unset or relative); empty with no home.
inline std::filesystem::path wsmac_config_path() {
    const auto dir = wsm::core::xdg_dir("XDG_CONFIG_HOME", ".config");
    return dir.empty() ? dir : dir / wsm::product::kDataDirName / "quince.conf";
}

} // namespace wsm::runtime
