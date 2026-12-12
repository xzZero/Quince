#pragma once
// Manual port forwarding rules (B-5): [ports] rules in .wsmacconfig, applied to the running QEMU
// as user-network host forwards over QMP (human-monitor-command hostfwd_add / hostfwd_remove).
// QEMU forgets them when it exits, so wsmacd applies every rule again to each new QEMU process.
//
// The netdev id is reims-ctl's: qemu.rs netdev() builds "-netdev user,id=net0,ipv6=off,...".
// HMP syntax (QEMU hmp-commands.hx, net/slirp.c at the pinned QEMU_REV): hostfwd_add
// [netdev_id] tcp|udp:[hostaddr]:hostport-[guestaddr]:guestport prints nothing on success and an
// error otherwise; hostfwd_remove [netdev_id] tcp|udp:[hostaddr]:hostport prints "... removed"
// or "... not found". slirp binds IPv4 only.
#include "wsm/ssh_port.hpp"
#include "wsm/product.hpp"
#include "wsm/runtime_host.hpp"
#include "wsm/wsmac_config.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace wsm::runtime {

inline constexpr const char* kUserNetdevId = "net0";

inline std::string hostfwd_address(const PortRule& r) {
    return std::string(r.udp ? "udp:" : "tcp:") + (r.lan ? "0.0.0.0:" : "127.0.0.1:") + std::to_string(r.host_port);
}
inline std::string hostfwd_add_command(const PortRule& r) {
    return std::string("hostfwd_add ") + kUserNetdevId + " " + hostfwd_address(r) + "-:" + std::to_string(r.guest_port);
}
inline std::string hostfwd_remove_command(const PortRule& r) {
    return std::string("hostfwd_remove ") + kUserNetdevId + " " + hostfwd_address(r);
}

// The QMP command that runs one HMP command line.
inline std::string hmp_json(const std::string& command_line) {
    return nlohmann::json{{"execute", "human-monitor-command"}, {"arguments", {{"command-line", command_line}}}}.dump();
}

// The HMP output in a QMP reply {"return": "<text>"}; nullopt for anything else.
inline std::optional<std::string> hmp_reply_text(const std::string& reply) {
    const auto j = nlohmann::json::parse(reply, nullptr, false);
    if (!j.is_object() || !j.contains("return") || !j["return"].is_string()) return std::nullopt;
    return j["return"].get<std::string>();
}

// Runs one HMP command line on the running QEMU: false when QEMU can't be reached; output = its text.
using Hmp = std::function<bool(const std::string& command_line, std::string& output)>;
// True when the rule's host port is free on this computer.
using PortProbe = std::function<bool(const PortRule&)>;

// Loopback rules: 127.0.0.1 and [::1] (L-214); LAN rules also the wildcard addresses.
inline bool port_rule_free(const PortRule& r) {
    return port_free(r.host_port, r.udp, false) && (!r.lan || port_free(r.host_port, r.udp, true));
}

// The selected instance's QEMU over its QMP socket. Never while setup drives the runtime (its
// Recovery typing shares that socket).
inline Hmp runtime_hmp(RuntimeHost& runtime) {
    return [&runtime](const std::string& line, std::string& out) {
        std::error_code ec;
        if (std::filesystem::exists(runtime.current().setup_running(), ec)) return false;
        std::string reply;
        if (!runtime.qmp(hmp_json(line), reply)) return false;
        const auto text = hmp_reply_text(reply);
        if (!text) return false;
        out = *text;
        return true;
    };
}

// Every change to the rules and to QEMU's host forwards holds this lock.
inline std::mutex& port_rules_mutex() {
    static std::mutex m;
    return m;
}

// Host ports no rule may take: Quince's API and file share, P1's SSH range (new instances' SSH forwards)
// and the instance's own SSH port (TCP only: the forward is TCP). "" = not reserved.
inline std::string reserved_port_error(uint16_t p, int ssh_port, bool udp) {
    const std::string port = std::to_string(p);
    const std::string tail = ". Choose another host port.";
    if (p == wsm::product::kApiPort) return "Port " + port + " is reserved for Quince's API" + tail;
    if (p == wsm::product::kWebDavPort) return "Port " + port + " is reserved for Quince's file share" + tail;
    if (!udp && p == ssh_port) return "Port " + port + " is reserved for macOS's SSH access" + tail;
    if (p >= wsm::product::kSshRangeFirst && p <= wsm::product::kSshRangeLast)
        return "Port " + port + " is reserved for Quince's SSH ports (" + std::to_string(wsm::product::kSshRangeFirst) + "-" +
               std::to_string(wsm::product::kSshRangeLast) + ")" + tail;
    return {};
}

// Why rule can't be added ("" = it can). auto_forwarded: the ports localhost forwarding holds now
// (TCP); ssh_port: the instance's SSH forward.
inline std::string port_rule_error(const PortRule& r, const std::vector<PortRule>& existing,
                                   const std::vector<uint16_t>& auto_forwarded, int ssh_port, const PortProbe& free) {
    const std::string port = std::to_string(r.host_port);
    if (!r.host_port || !r.guest_port) return "Ports are numbers from 1 to 65535.";
    if (const auto why = reserved_port_error(r.host_port, ssh_port, r.udp); !why.empty()) return why;
    if (std::any_of(existing.begin(), existing.end(), [&](const PortRule& o) { return o.udp == r.udp && o.host_port == r.host_port; }))
        return std::string("There is already a ") + (r.udp ? "UDP" : "TCP") + " rule for host port " + port + ".";
    if (existing.size() >= kMaxPortRules) return "Quince allows at most " + std::to_string(kMaxPortRules) + " rules.";
    if (!r.udp && std::find(auto_forwarded.begin(), auto_forwarded.end(), r.host_port) != auto_forwarded.end())
        return "Port " + port + " is forwarded from macOS automatically now. Add it to Ports not to forward on the Network page and restart macOS first.";
    if (!free(r)) return "Port " + port + " is already in use on this computer. Close the program that uses it, or choose another host port.";
    return {};
}

// The forwards WSMac added to one QEMU process (pid), guarded by port_rules_mutex(). Only these are
// ever removed: the instance's SSH forward (reims-ctl's command line) is on the same netdev, and
// hostfwd_remove takes any forward on that address and port (GL1).
struct AppliedForwards {
    uint32_t pid = 0;
    std::vector<PortRule> rules;
    // The list for pid; a new pid is a new QEMU process, which has none of them.
    std::vector<PortRule>& of(uint32_t p) {
        if (p != pid) { pid = p; rules.clear(); }
        return rules;
    }
};
inline AppliedForwards& applied_forwards() {
    static AppliedForwards a;
    return a;
}

inline std::vector<PortRule>::iterator find_forward(std::vector<PortRule>& applied, const PortRule& r) {
    return std::find_if(applied.begin(), applied.end(), [&](const PortRule& o) { return o.udp == r.udp && o.host_port == r.host_port; });
}

// Takes the rule's forward out of QEMU when WSMac added it there (applied); a forward WSMac did not
// add is left alone. False when QEMU can't be reached. "not found" is fine.
inline bool remove_port_rule(const PortRule& r, const Hmp& hmp, std::vector<PortRule>& applied) {
    const auto it = find_forward(applied, r);
    if (it == applied.end()) return true;
    std::string out;
    if (!hmp(hostfwd_remove_command(*it), out)) return false;
    applied.erase(it);
    return true;
}

// Puts the rule into QEMU, after taking out the copy WSMac added before (so applying twice is safe).
// nullopt when QEMU can't be reached, "" when applied (and recorded in applied), else why not.
inline std::optional<std::string> apply_port_rule(const PortRule& r, const Hmp& hmp, const PortProbe& free,
                                                  std::vector<PortRule>& applied) {
    if (!remove_port_rule(r, hmp, applied)) return std::nullopt;
    if (!free(r)) return "host port " + std::to_string(r.host_port) + " is in use";
    std::string out;
    if (!hmp(hostfwd_add_command(r), out)) return std::nullopt;
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    if (out.empty()) applied.push_back(r);   // hostfwd_add prints nothing on success
    return out;
}

// Applies every rule once to each new QEMU process. tick() runs on wsmacd's supervise loop with
// the QEMU pid (0 = none), its instance and that instance's SSH port; a pass that can't reach QEMU
// is tried again.
class PortRuleSync {
public:
    void tick(uint32_t pid, const std::string& instance, int ssh_port, const std::function<std::vector<PortRule>()>& rules,
              const Hmp& hmp, const PortProbe& free, const std::function<void(const std::string&)>& log) {
        if (!pid) {
            if (applied_pid_) { std::lock_guard<std::mutex> l(port_rules_mutex()); applied_forwards().of(0); }
            applied_pid_ = 0;
            return;
        }
        if (pid == applied_pid_) return;
        std::lock_guard<std::mutex> l(port_rules_mutex());
        auto& applied = applied_forwards().of(pid);
        for (const auto& r : rules()) {
            if (!r.udp && r.host_port == ssh_port) {   // GL1: never take over the instance's SSH forward
                log("rule " + port_rule_text(r) + " skipped: it is " + instance + "'s SSH port");
                continue;
            }
            if (const auto why = reserved_port_error(r.host_port, ssh_port, r.udp); !why.empty()) {   // a hand-written rule; the same test as ports/add
                log("rule " + port_rule_text(r) + " skipped: " + why);
                continue;
            }
            if (find_forward(applied, r) != applied.end()) continue;   // already in this QEMU
            const auto err = apply_port_rule(r, hmp, free, applied);
            if (!err) return;   // QEMU went away or setup runs: the next tick tries again
            log("rule " + port_rule_text(r) + (err->empty() ? " applied" : " not applied: " + *err));
        }
        applied_pid_ = pid;
    }

private:
    uint32_t applied_pid_ = 0;
};

// One supervise-loop pass (every 5 s): the saved rules go into a QEMU process once QMP answers.
inline void sync_port_rules(PortRuleSync& sync, const RtStatus& rs, const std::string& root, const Hmp& hmp, const PortProbe& free,
                            const std::function<void(const std::string&)>& log) {
    sync.tick(rs.pid, rs.instance, runtime_ssh_port(root, rs.instance),
              [] { return load_wsmac_config(wsmac_config_path()).port_rules; }, hmp, free, log);
}

// What quinced's supervise loop runs every 5 s: reads the runtime's state and puts the saved rules into a new
// QEMU once its QMP answers (a pass that can't reach QMP is retried by the next). Returns the state it read.
inline RtStatus port_rule_pass(PortRuleSync& sync, RuntimeHost& runtime, const std::string& root, const PortProbe& free,
                               const std::function<void(const std::string&)>& log) {
    const RtStatus rs = runtime.status();
    sync_port_rules(sync, rs, root, runtime_hmp(runtime), free, log);
    return rs;
}

} // namespace wsm::runtime
