#pragma once
// Host user config %USERPROFILE%\.wsmacconfig (owned by wsmacd and the CLI). Guest-only keys
// live in the guest's /etc/wsmac.conf, read by wsmac-boot.sh. Unknown keys and bad values give
// a warning and keep the default; the caller logs the warnings.
#include "wsm/host_proxy.hpp"
#include "wsm/ini.hpp"

#include <windows.h>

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
inline const std::vector<std::string> kInteropRuleNames = {"code", "explorer"};

struct WsmacConfig {
    bool automount_enabled = true;             // automount.enabled: C2 letter links
    bool interop_enabled = true;               // interop.enabled: D1 answers 403 when false
    bool interop_append_windows_path = true;   // interop.appendWindowsPath: D3
    std::vector<std::string> interop_allow = {"code", "explorer"};   // interop.allow
    bool network_localhost_forwarding = true;  // network.localhostForwarding: E2
    std::vector<uint16_t> network_exclude_ports;   // network.excludePorts: E1 excluded
    std::string user_default = "wsm";          // user.default: default -u for the CLI
    std::string proxy_mode = "auto";           // proxy.mode: auto (follow Windows), manual, off
    std::string proxy_server;                  // proxy.server: manual only, "host:port" or "http=a:1;https=b:2"
    std::string proxy_bypass;                  // proxy.bypass: manual only, host patterns
    uint64_t max_disk_bytes = 2ull << 40;      // resources.maxDiskSize: the largest disk Settings may grow to
    std::vector<std::string> warnings;
};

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
        else if (key == "interop.enabled") set_bool(cfg.interop_enabled);
        else if (key == "interop.appendWindowsPath") set_bool(cfg.interop_append_windows_path);
        else if (key == "network.localhostForwarding") set_bool(cfg.network_localhost_forwarding);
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
    return cfg;
}

// The keys the Manager may change (P6 U3), and whether a change applies at once ("now": read on
// each use) or the next time macOS starts ("restart": read when the guest connects). interop.allow
// is not here: its rules are a security boundary and stay file-only.
struct WsmacSettableKey { const char* key; bool now; };
inline const std::vector<WsmacSettableKey> kWsmacSettableKeys = {
    {"automount.enabled", false},          // guest setup at each share mount
    {"interop.enabled", true},             // read per interop request
    {"interop.appendWindowsPath", false},  // guest setup
    {"network.localhostForwarding", false},// the port watcher's session
    {"network.excludePorts", false},
    {"user.default", true},                // read by each wsmac run
    {"proxy.mode", false},                 // wsmac sessions at once; the system proxy at the next start
    {"proxy.server", false},
    {"proxy.bypass", false},
    {"resources.maxDiskSize", true},       // read by each disk resize
};

inline const WsmacSettableKey* find_settable_key(std::string_view key) {
    for (const auto& k : kWsmacSettableKeys)
        if (key == k.key) return &k;
    return nullptr;
}

// Why value cannot be stored under key ("" = it can): an unknown or file-only key, a control
// character (it would break the line), or the parser's own warning for it.
inline std::string wsmac_config_value_error(std::string_view key, std::string_view value) {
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

inline std::filesystem::path wsmac_config_path() {
    wchar_t profile[MAX_PATH] = {};
    const DWORD n = GetEnvironmentVariableW(L"USERPROFILE", profile, MAX_PATH);
    return std::filesystem::path(n > 0 && n < MAX_PATH ? profile : L"") / L".wsmacconfig";
}

} // namespace wsm::runtime
