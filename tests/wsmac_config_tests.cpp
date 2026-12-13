// INI parser and the host .wsmacconfig: defaults, typed keys, warnings for bad input.
#include "wsm/ini.hpp"
#include "wsm/wsmac_config.hpp"

#include <unistd.h>

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace {

bool has_warning(const std::vector<std::string>& warnings, const std::string& part) {
    for (const auto& w : warnings) if (w.find(part) != std::string::npos) return true;
    return false;
}

} // namespace

int main() {
    using wsm::runtime::parse_wsmac_config;

    // INI basics: sections, trimming, comments, CRLF, BOM, bad lines.
    const auto ini = wsm::core::parse_ini("\xEF\xBB\xBF top = 1\r\n[a]\r\n k = v w \r\n; c\r\n# c\r\nnoequals\r\n[b\r\n=x\r\n");
    CHECK(ini.values.at("top") == "1");
    CHECK(ini.values.at("a.k") == "v w");
    CHECK(ini.values.size() == 2);
    CHECK(ini.warnings.size() == 3);
    CHECK(has_warning(ini.warnings, "line 6"));

    // Defaults.
    const auto d = parse_wsmac_config("");
    CHECK(d.automount_enabled && d.interop_enabled && d.interop_append_host_path && d.network_localhost_forwarding);
    CHECK(d.interop_allow == std::vector<std::string>({"xdg-open", "code"}));
    CHECK(d.network_exclude_ports.empty());
    CHECK(!d.automount_allow_hard_links);   // L-106: hard links refused by default
    CHECK(parse_wsmac_config("[automount]\nallowHardLinks = true\n").automount_allow_hard_links);
    CHECK(d.user_default == "wsm");
    // Passwordless sudo for wsm: on by default (as every install had it), settable, next start.
    CHECK(d.user_passwordless_sudo);
    CHECK(!parse_wsmac_config("[user]\npasswordlessSudo = false\n").user_passwordless_sudo);
    const auto ps = parse_wsmac_config("[user]\npasswordlessSudo = yes\n");
    CHECK(ps.user_passwordless_sudo && has_warning(ps.warnings, "yes"));
    CHECK(wsm::runtime::find_settable_key("user.passwordlessSudo") != nullptr && !wsm::runtime::find_settable_key("user.passwordlessSudo")->now);
    CHECK(wsm::runtime::wsmac_config_value_error("user.passwordlessSudo", "false").empty());
    CHECK(!d.interop_git_credentials);   // P4 E3 (D-8, Q-P4-3): off unless the user turns it on
    CHECK(d.warnings.empty());
    CHECK(parse_wsmac_config("[interop]\ngitCredentials = true\n").interop_git_credentials);
    CHECK(!parse_wsmac_config("[interop]\ngitCredentials = yes\n").interop_git_credentials);
    // A security boundary like interop.allow: file-only, never set from the Manager.
    CHECK(wsm::runtime::find_settable_key("interop.gitCredentials") == nullptr);
    // Security review M1: the hosts it may answer for, exact names with an optional port; empty
    // by default (so nothing is shared), file-only too.
    CHECK(d.interop_git_credential_hosts.empty());
    const auto gh = parse_wsmac_config("[interop]\ngitCredentialHosts = github.com, Dev.Azure.com,git.example.com:8443\n");
    CHECK(gh.interop_git_credential_hosts == std::vector<std::string>({"github.com", "dev.azure.com", "git.example.com:8443"}));
    CHECK(gh.warnings.empty());
    const auto bad = parse_wsmac_config("[interop]\ngitCredentialHosts = *.github.com, a b, x:, x:99999, ok.example\n");
    CHECK(bad.interop_git_credential_hosts == std::vector<std::string>({"ok.example"}) && bad.warnings.size() == 4);
    CHECK(wsm::runtime::find_settable_key("interop.gitCredentialHosts") == nullptr);

    // Plan vector.
    const auto n = parse_wsmac_config("[network]\nlocalhostForwarding=false\nexcludePorts=5432, 6379\n# c\n");
    CHECK(!n.network_localhost_forwarding);
    CHECK(n.network_exclude_ports == std::vector<uint16_t>({5432, 6379}));
    CHECK(n.warnings.empty());

    // Every key typed.
    const auto all = parse_wsmac_config(
        "[automount]\nenabled=false\n[interop]\nenabled=false\nappendHostPath=false\nallow=xdg-open\n"
        "[user]\ndefault=dev_1\n");
    CHECK(!all.automount_enabled && !all.interop_enabled && !all.interop_append_host_path);
    CHECK(all.interop_allow == std::vector<std::string>({"xdg-open"}));
    CHECK(all.user_default == "dev_1");
    CHECK(all.warnings.empty());

    // F1: explorer has no rule on Linux; the old key name is unknown now.
    const auto ex = parse_wsmac_config("[interop]\nallow=xdg-open,code,explorer\nappendWindowsPath=false\n");
    CHECK(ex.interop_allow == std::vector<std::string>({"xdg-open", "code"}) && has_warning(ex.warnings, "explorer") && has_warning(ex.warnings, "interop.appendWindowsPath") && ex.interop_append_host_path);
    CHECK(parse_wsmac_config("").interop_allow == std::vector<std::string>({"xdg-open", "code"}));
    const auto gc = parse_wsmac_config("[interop]\ngitCredentials=true\ngitCredentialHosts=GitHub.com, git.example.com:8443, bad host\n");
    CHECK(gc.interop_git_credentials && gc.interop_git_credential_hosts == std::vector<std::string>({"github.com", "git.example.com:8443"}) && has_warning(gc.warnings, "bad host"));

    // Only names with a built-in rule are kept.
    const auto a = parse_wsmac_config("[interop]\nallow=code,cmd\n");
    CHECK(a.interop_allow == std::vector<std::string>({"code"}));
    CHECK(has_warning(a.warnings, "cmd"));

    // Bad values warn and keep the default; unknown keys warn; nothing throws.
    const auto b = parse_wsmac_config(
        "[network]\nlocalhostForwarding=yes\nexcludePorts=80, 70000, x, 0\n[user]\ndefault=a;b\n[bogus]\nkey=1\n"
        "garbage line\n");
    CHECK(b.network_localhost_forwarding);
    CHECK(b.network_exclude_ports == std::vector<uint16_t>({80}));
    CHECK(b.user_default == "wsm");
    CHECK(has_warning(b.warnings, "network.localhostForwarding"));
    CHECK(has_warning(b.warnings, "70000"));
    CHECK(has_warning(b.warnings, "'x'"));
    CHECK(has_warning(b.warnings, "user.default"));
    CHECK(has_warning(b.warnings, "bogus.key"));
    CHECK(has_warning(b.warnings, "line 8"));

    // [proxy]: mode auto (default), manual or off; server and bypass checked by the proxy parser.
    CHECK(d.proxy_mode == "auto" && d.proxy_server.empty() && d.proxy_bypass.empty());
    const auto px = parse_wsmac_config("[proxy]\nmode=manual\nserver=proxy.corp:8080\nbypass=*.corp;intranet\n");
    CHECK(px.proxy_mode == "manual" && px.proxy_server == "proxy.corp:8080" && px.proxy_bypass == "*.corp;intranet");
    CHECK(px.warnings.empty());
    const auto bad_px = parse_wsmac_config("[proxy]\nmode=on\nserver=proxy.corp\nbypass=a b'c\n");
    CHECK(bad_px.proxy_mode == "auto" && bad_px.proxy_server.empty() && bad_px.proxy_bypass.empty());
    CHECK(has_warning(bad_px.warnings, "proxy.mode") && has_warning(bad_px.warnings, "proxy.server") &&
          has_warning(bad_px.warnings, "proxy.bypass"));
    CHECK(has_warning(parse_wsmac_config("[proxy]\nserver=ftp=a:21\n").warnings, "no http or https proxy"));

    // set_keeps_comments (P6 U3): only the key's line changes; everything else byte for byte.
    using wsm::runtime::set_wsmac_config_value;
    const std::string file = "# my settings\n[network]\nlocalhostForwarding = true ; keep\n[automount]\n; note\nenabled=true\nfoo = 1\n\n[user]\ndefault=dev\n";
    CHECK(set_wsmac_config_value(file, "automount", "enabled", "false") ==
          "# my settings\n[network]\nlocalhostForwarding = true ; keep\n[automount]\n; note\nenabled = false\nfoo = 1\n\n[user]\ndefault=dev\n");
    // A missing key goes after the section's last non-blank line.
    CHECK(set_wsmac_config_value(file, "network", "excludePorts", "5432") ==
          "# my settings\n[network]\nlocalhostForwarding = true ; keep\nexcludePorts = 5432\n[automount]\n; note\nenabled=true\nfoo = 1\n\n[user]\ndefault=dev\n");
    CHECK(set_wsmac_config_value(file, "automount", "x", "1").find("foo = 1\nx = 1\n\n[user]") != std::string::npos);
    // set_adds_section: appended, in the file's own line ends; a last line without one gets one.
    CHECK(set_wsmac_config_value("", "proxy", "mode", "off") == "[proxy]\nmode = off\n");
    CHECK(set_wsmac_config_value("[user]\r\ndefault=a", "proxy", "mode", "off") == "[user]\r\ndefault=a\r\n[proxy]\r\nmode = off\r\n");
    CHECK(set_wsmac_config_value("[user]\r\ndefault=a\r\n", "user", "default", "b") == "[user]\r\ndefault = b\r\n");
    // Duplicates all take the value (the parser's last one wins either way); other sections untouched.
    CHECK(set_wsmac_config_value("[a]\nk=1\n[b]\nk=2\n[a]\nk=3\n", "a", "k", "9") == "[a]\nk = 9\n[b]\nk=2\n[a]\nk = 9\n");
    CHECK(parse_wsmac_config(set_wsmac_config_value(file, "automount", "enabled", "false")).automount_enabled == false);
    // L3: a leading UTF-8 BOM (Notepad) does not hide the first section
    CHECK(set_wsmac_config_value("\xEF\xBB\xBF[user]\ndefault=a\n", "user", "default", "b") == "[user]\ndefault = b\n");

    // What the Manager may write: listed keys only, no control characters, the parser's warning.
    using wsm::runtime::wsmac_config_value_error;
    CHECK(wsmac_config_value_error("automount.enabled", "false").empty());
    CHECK(wsmac_config_value_error("proxy.server", "http=localhost:8080;https=p:443").empty());
    CHECK(wsmac_config_value_error("network.excludePorts", "").empty());
    CHECK(wsmac_config_value_error("interop.allow", "code").find("cannot be changed") != std::string::npos);
    CHECK(wsmac_config_value_error("bogus.key", "1").find("cannot be changed") != std::string::npos);
    CHECK(wsmac_config_value_error("network.excludePorts", "70000").find("70000") != std::string::npos);
    CHECK(wsmac_config_value_error("user.default", "a\nb").find("control character") != std::string::npos);
    CHECK(wsmac_config_value_error("proxy.mode", "auto\r").find("control character") != std::string::npos);
    CHECK(!wsmac_config_value_error("automount.enabled", "yes").empty());
    CHECK(wsmac_config_value_error("automount.allowHardLinks", "true").empty() && !wsmac_config_value_error("automount.allowHardLinks", "1").empty());
    CHECK(wsm::runtime::find_settable_key("automount.allowHardLinks")->now);
    CHECK(!wsmac_config_value_error("user.default", "Root").empty());
    CHECK(wsm::runtime::find_settable_key("interop.enabled")->now && !wsm::runtime::find_settable_key("proxy.mode")->now);

    // Dynamic resources D4: the disk cap, resources.maxDiskSize, 64G to 64T, default 2T.
    using wsm::runtime::parse_disk_size;
    CHECK(parse_disk_size("160G") == 160ull << 30 && parse_disk_size("2T") == 2ull << 40 && parse_disk_size("1536g") == 1536ull << 30);
    CHECK(!parse_disk_size("") && !parse_disk_size("G") && !parse_disk_size("10") && !parse_disk_size("1.5T") &&
          !parse_disk_size("-1G") && !parse_disk_size("99999999999999999999G") && !parse_disk_size("5M"));
    CHECK(wsm::runtime::parse_wsmac_config("").max_disk_bytes == 2ull << 40);
    CHECK(wsm::runtime::parse_wsmac_config("[resources]\nmaxDiskSize = 3T\n").max_disk_bytes == 3ull << 40);
    const auto small = wsm::runtime::parse_wsmac_config("[resources]\nmaxDiskSize = 32G\n");
    CHECK(small.max_disk_bytes == 2ull << 40 && small.warnings.size() == 1);
    CHECK(wsm::runtime::parse_wsmac_config("[resources]\nmaxDiskSize = 65T\n").max_disk_bytes == 2ull << 40);
    CHECK(wsmac_config_value_error("resources.maxDiskSize", "512G").empty());
    CHECK(!wsmac_config_value_error("resources.maxDiskSize", "lots").empty());
    CHECK(wsm::runtime::find_settable_key("resources.maxDiskSize")->now);

    // WSMac B-6 [input] scrollDirection: traditional (the default) or natural; settable, applied at once.
    CHECK(!wsm::runtime::parse_wsmac_config("").scroll_natural);
    CHECK(!wsm::runtime::parse_wsmac_config("[input]\nscrollDirection = traditional\n").scroll_natural);
    {
        const auto nat = wsm::runtime::parse_wsmac_config("[input]\nscrollDirection = natural\n");
        CHECK(nat.scroll_natural && nat.warnings.empty());
        const auto bad = wsm::runtime::parse_wsmac_config("[input]\nscrollDirection = windows\nwheelSpeed = 2\n");
        CHECK(!bad.scroll_natural && bad.warnings.size() == 2);
        CHECK(has_warning(bad.warnings, "input.scrollDirection: 'windows' is not traditional or natural"));
        CHECK(has_warning(bad.warnings, "input.wheelSpeed: unknown key"));
    }
    CHECK(wsm::runtime::find_settable_key("input.scrollDirection") && wsm::runtime::find_settable_key("input.scrollDirection")->now);
    CHECK(wsmac_config_value_error("input.scrollDirection", "natural").empty());
    CHECK(wsmac_config_value_error("input.scrollDirection", "traditional").empty());
    CHECK(!wsmac_config_value_error("input.scrollDirection", "Natural").empty());

    // Auto-update (0.3.0) [update]: check = daily (default) | off, channel = stable (default) | prerelease; settable.
    CHECK(d.update_check_daily && !d.update_prerelease);
    {
        const auto u = wsm::runtime::parse_wsmac_config("[update]\ncheck = off\nchannel = prerelease\n");
        CHECK(!u.update_check_daily && u.update_prerelease && u.warnings.empty());
        const auto back = wsm::runtime::parse_wsmac_config("[update]\ncheck = daily\nchannel = stable\n");
        CHECK(back.update_check_daily && !back.update_prerelease && back.warnings.empty());
        const auto bad = wsm::runtime::parse_wsmac_config("[update]\ncheck = weekly\nchannel = beta\n");
        CHECK(bad.update_check_daily && !bad.update_prerelease && bad.warnings.size() == 2);
        CHECK(has_warning(bad.warnings, "update.check: 'weekly' is not daily or off"));
        CHECK(has_warning(bad.warnings, "update.channel: 'beta' is not stable or prerelease"));
    }
    CHECK(wsm::runtime::find_settable_key("update.check") && wsm::runtime::find_settable_key("update.check")->now);
    CHECK(wsm::runtime::find_settable_key("update.channel") && wsm::runtime::find_settable_key("update.channel")->now);
    CHECK(wsmac_config_value_error("update.check", "off").empty());   // quince --config set update.check off
    CHECK(wsmac_config_value_error("update.channel", "prerelease").empty());
    CHECK(!wsmac_config_value_error("update.check", "Off").empty());

    // KB-1 [keyboard]: preset, per-key overrides, translateShortcuts, captureSystemKeys.
    {
        using wsm::runtime::MacKey;
        const auto k0 = wsm::runtime::parse_wsmac_config("").keyboard;
        CHECK(!k0.mac_style && !k0.translate_shortcuts && !k0.capture_system_keys);
        for (auto k : k0.keys) CHECK(k == MacKey::Preset);
        const auto k1 = wsm::runtime::parse_wsmac_config(
            "[keyboard]\npreset = mac-style\nleftAlt = command\nleftSuper = option\ncapsLock = escape\nrightAlt = none\n"
            "rightCtrl = default\ntranslateShortcuts = true\ncaptureSystemKeys = true\n");
        CHECK(k1.warnings.empty());
        CHECK(k1.keyboard.mac_style && k1.keyboard.translate_shortcuts && k1.keyboard.capture_system_keys);
        CHECK(k1.keyboard.keys[4] == MacKey::Command && k1.keyboard.keys[2] == MacKey::Option);
        CHECK(k1.keyboard.keys[6] == MacKey::Escape && k1.keyboard.keys[5] == MacKey::None && k1.keyboard.keys[1] == MacKey::Preset);
        CHECK(wsm::runtime::parse_wsmac_config("[keyboard]\npreset = pc-style\n").warnings.empty());
        // P3 W3: the old Windows names are warned about and ignored.
        {
            const auto old = wsm::runtime::parse_wsmac_config("[keyboard]\npreset = windows-style\nleftWin = command\nrightWin = none\n");
            CHECK(!old.keyboard.mac_style && old.keyboard.keys[2] == MacKey::Preset && old.keyboard.keys[3] == MacKey::Preset);
            CHECK(old.warnings.size() == 3);
            CHECK(has_warning(old.warnings, "keyboard.preset: 'windows-style' is not pc-style or mac-style"));
            CHECK(has_warning(old.warnings, "keyboard.leftWin: unknown key"));
            CHECK(!wsmac_config_value_error("keyboard.leftWin", "command").empty());
            CHECK(wsm::runtime::parse_wsmac_config("[keyboard]\nleftSuper = command\n").warnings.empty());
            CHECK(wsm::runtime::parse_wsmac_config("[keyboard]\nleftSuper = command\n").keyboard.keys[2] == MacKey::Command);
            // A change that leaves no Command key is refused with the no-Command warning (the route answers 400).
            CHECK(wsm::runtime::parse_wsmac_config("[keyboard]\nleftCtrl = control\nrightCtrl = control\nleftSuper = none\nrightSuper = none\n")
                      .warnings == std::vector<std::string>{wsm::runtime::kKeyboardNoCommand});
        }
        // Unknown keys and values are refused with a warning; the default stays.
        const auto bad = wsm::runtime::parse_wsmac_config(
            "[keyboard]\npreset = linux\nleftCtrl = cmd\nleftShift = command\ntranslateShortcuts = on\n");
        CHECK(!bad.keyboard.mac_style && bad.keyboard.keys[0] == MacKey::Preset && !bad.keyboard.translate_shortcuts);
        CHECK(bad.warnings.size() == 4);
        CHECK(has_warning(bad.warnings, "keyboard.preset: 'linux' is not pc-style or mac-style"));
        CHECK(has_warning(bad.warnings, "keyboard.leftCtrl: 'cmd' is not"));
        CHECK(has_warning(bad.warnings, "keyboard.leftShift: unknown key"));
        // A mapping that leaves no Command key is refused: the preset's own keys are used.
        const auto no_cmd = wsm::runtime::parse_wsmac_config("[keyboard]\nleftCtrl = control\nrightCtrl = option\n");
        CHECK(no_cmd.keyboard.keys[0] == MacKey::Preset && no_cmd.keyboard.keys[1] == MacKey::Preset);
        CHECK(no_cmd.warnings.size() == 1 && no_cmd.warnings[0] == wsm::runtime::kKeyboardNoCommand);
        CHECK(wsm::runtime::parse_wsmac_config("[keyboard]\nleftCtrl = control\nrightCtrl = option\ncapsLock = command\n").warnings.empty());
        // Settable from the Manager, applied at once (no macOS restart).
        for (const char* key : {"keyboard.preset", "keyboard.leftCtrl", "keyboard.rightCtrl", "keyboard.leftSuper", "keyboard.rightSuper",
                                "keyboard.leftAlt", "keyboard.rightAlt", "keyboard.capsLock", "keyboard.translateShortcuts",
                                "keyboard.captureSystemKeys"})
            CHECK(wsm::runtime::find_settable_key(key) && wsm::runtime::find_settable_key(key)->now);
        CHECK(wsmac_config_value_error("keyboard.preset", "mac-style").empty());
        CHECK(wsmac_config_value_error("keyboard.capsLock", "default").empty());
        CHECK(!wsmac_config_value_error("keyboard.capsLock", "shift").empty());
        CHECK(!wsmac_config_value_error("keyboard.leftShift", "command").empty());
    }

    {   // B-5: [ports] rules = protocol:hostPort:guestPort[:lan], one line, comma separated.
        const auto c = parse_wsmac_config("[ports]\nrules = tcp:2222:22, udp:5000:5001:lan ,tcp:8080:80\n");
        CHECK(c.warnings.empty());
        CHECK(c.port_rules.size() == 3);
        CHECK(!c.port_rules[0].udp && c.port_rules[0].host_port == 2222 && c.port_rules[0].guest_port == 22 && !c.port_rules[0].lan);
        CHECK(c.port_rules[1].udp && c.port_rules[1].host_port == 5000 && c.port_rules[1].guest_port == 5001 && c.port_rules[1].lan);
        CHECK(wsm::runtime::format_port_rules(c.port_rules) == "tcp:2222:22, udp:5000:5001:lan, tcp:8080:80");
        CHECK(parse_wsmac_config("").port_rules.empty());
        // Bad rules are dropped with a warning each; the good ones stay.
        for (const char* bad : {"tcp:0:22", "tcp:65536:22", "tcp:22", "sctp:1:1", "TCP:1:1", "tcp:1:1:wan", "tcp:1:1:lan:x",
                                "tcp:+1:1", "tcp:1:", "tcp:17621:1", "udp:17622:1"}) {
            const auto one_bad = parse_wsmac_config(std::string("[ports]\nrules = tcp:9000:90, ") + bad + "\n");
            CHECK(one_bad.port_rules.size() == 1 && one_bad.warnings.size() == 1);
            CHECK(has_warning(one_bad.warnings, std::string("'") + bad + "'"));
        }
        // One rule per host port and protocol; TCP and UDP may share a port.
        const auto dup = parse_wsmac_config("[ports]\nrules = tcp:2222:22, tcp:2222:23, udp:2222:22\n");
        CHECK(dup.port_rules.size() == 2 && has_warning(dup.warnings, "repeats"));
        std::string many = "[ports]\nrules = ";
        for (int p = 1; p <= 70; ++p) many += "tcp:" + std::to_string(20000 + p) + ":80, ";
        const auto capped = parse_wsmac_config(many + "\n");
        CHECK(capped.port_rules.size() == wsm::runtime::kMaxPortRules && has_warning(capped.warnings, "more than 64"));
        // Only the ports routes write rules, not the generic settings route.
        CHECK(!wsm::runtime::find_settable_key("ports.rules"));
    }

    {   // [experimental]: off by default; each key parses; bad value warns and stays false; settable, next start.
        const auto e0 = parse_wsmac_config("").experimental;
        CHECK(!e0.text_input && !e0.horizontal_scroll && !e0.quiet_watcher && !e0.fractional_scale);
        const auto on = parse_wsmac_config("[experimental]\ntextInput = true\nhorizontalScroll = true\nquietWatcher = true\n");
        CHECK(on.experimental.text_input && on.experimental.horizontal_scroll && on.experimental.quiet_watcher && on.warnings.empty());
        const auto off = parse_wsmac_config("[experimental]\ntextInput = false\nhorizontalScroll = false\nquietWatcher = false\n");
        CHECK(!off.experimental.text_input && !off.experimental.horizontal_scroll && !off.experimental.quiet_watcher && off.warnings.empty());
        const auto one = parse_wsmac_config("[experimental]\nhorizontalScroll = true\n").experimental;
        CHECK(!one.text_input && one.horizontal_scroll && !one.quiet_watcher);
        const auto fs = parse_wsmac_config("[experimental]\nfractionalScale = true\n");
        CHECK(fs.experimental.fractional_scale && !fs.experimental.text_input && fs.warnings.empty());
        CHECK(!parse_wsmac_config("[experimental]\nfractionalScale = 2\n").experimental.fractional_scale);
        const auto bad = parse_wsmac_config("[experimental]\ntextInput = yes\nhorizontalScroll = 1\nquietWatcher = on\n");
        CHECK(!bad.experimental.text_input && !bad.experimental.horizontal_scroll && !bad.experimental.quiet_watcher);
        CHECK(bad.warnings.size() == 3 && has_warning(bad.warnings, "experimental.textInput: 'yes' is not true or false"));
        CHECK(!e0.dirty_windows_only);   // P5 F2
        const auto dw = parse_wsmac_config("[experimental]\ndirtyWindowsOnly = true\n");
        CHECK(dw.experimental.dirty_windows_only && !dw.experimental.quiet_watcher && dw.warnings.empty());
        const auto dw_bad = parse_wsmac_config("[experimental]\ndirtyWindowsOnly = on\n");
        CHECK(!dw_bad.experimental.dirty_windows_only && has_warning(dw_bad.warnings, "experimental.dirtyWindowsOnly: 'on' is not true or false"));
        for (const char* key : {"experimental.textInput", "experimental.horizontalScroll", "experimental.quietWatcher", "experimental.fractionalScale",
                                "experimental.dirtyWindowsOnly"}) {
            CHECK(wsm::runtime::find_settable_key(key) && !wsm::runtime::find_settable_key(key)->now);
            CHECK(wsmac_config_value_error(key, "true").empty() && wsmac_config_value_error(key, "false").empty());
            CHECK(!wsmac_config_value_error(key, "maybe").empty());
        }
        const auto set = wsm::runtime::set_wsmac_config_value("", "experimental", "quietWatcher", "true");
        CHECK(set == "[experimental]\nquietWatcher = true\n" && parse_wsmac_config(set).experimental.quiet_watcher);
    }

    {   // P5 K1: runtime.diskCache = writeback (default, no QEMU option) | direct; file only, never shipped on without numbers.
        CHECK(parse_wsmac_config("").runtime_disk_cache == "writeback");
        const auto dc = parse_wsmac_config("[runtime]\ndiskCache = direct\n");
        CHECK(dc.runtime_disk_cache == "direct" && dc.warnings.empty());
        const auto bad = parse_wsmac_config("[runtime]\ndiskCache = native\n");
        CHECK(bad.runtime_disk_cache == "writeback" && has_warning(bad.warnings, "runtime.diskCache: 'native' is not writeback or direct"));
        CHECK(!wsm::runtime::find_settable_key("runtime.diskCache") && !wsmac_config_value_error("runtime.diskCache", "direct").empty());
    }

    // A missing file gives the defaults without warnings; an existing one is read.
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("wsmac-config-test-" + std::to_string(getpid()));
    std::error_code ec;
    fs::create_directories(dir, ec);
    const auto missing = wsm::runtime::load_wsmac_config(dir / "none");
    CHECK(missing.network_localhost_forwarding && missing.warnings.empty());
    CHECK(missing.user_default == "wsm" && missing.interop_append_host_path && missing.interop_allow == d.interop_allow);   // F1 keys too
    std::ofstream(dir / ".wsmacconfig", std::ios::binary) << "[user]\r\ndefault=root\r\n";
    const auto loaded = wsm::runtime::load_wsmac_config(dir / ".wsmacconfig");
    fs::remove_all(dir, ec);
    CHECK(loaded.user_default == "root");

    // The path comes from $XDG_CONFIG_HOME.
    setenv("XDG_CONFIG_HOME", "/x/config", 1);
    CHECK(wsm::runtime::wsmac_config_path() == fs::path("/x/config/quince/quince.conf"));

    std::cout << "wsmac_config_tests: ok\n";
    return 0;
}
