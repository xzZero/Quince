// Manual port forwarding rules (B-5): the exact HMP command lines, the QMP wrapping, the checks
// a new rule must pass, the apply-once-per-QEMU sync, and the UDP / IPv6 free-port probe. No
// QEMU runs; only loopback sockets are bound.
#include "wsm/conf_file.hpp"
#include "wsm/port_rules.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
#include <string>
#include <vector>

#define CHECK_VOID(cond) do { if (!(cond)) { std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; std::abort(); } } while (0)
#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

using wsm::runtime::PortRule;
using wsm::runtime::ConfResult;
using wsm::runtime::read_conf_file;
using wsm::runtime::update_conf_file;

namespace {

// A socket of type bound to the loopback address of family on port (0 = any); -1 on failure.
int bind_loopback(int family, int type, uint16_t port) {
    const int s = socket(family, type, 0);
    if (s < 0) return s;
    sockaddr_storage a{};
    socklen_t len = 0;
    if (family == AF_INET6) {
        auto* a6 = reinterpret_cast<sockaddr_in6*>(&a);
        a6->sin6_family = AF_INET6; a6->sin6_port = htons(port); a6->sin6_addr = in6addr_loopback; len = sizeof(*a6);
    } else {
        auto* a4 = reinterpret_cast<sockaddr_in*>(&a);
        a4->sin_family = AF_INET; a4->sin_port = htons(port); inet_pton(AF_INET, "127.0.0.1", &a4->sin_addr); len = sizeof(*a4);
    }
    if (bind(s, reinterpret_cast<sockaddr*>(&a), len) != 0) { close(s); return -1; }
    return s;
}

uint16_t port_of(int s) {
    sockaddr_storage a{};
    socklen_t len = sizeof(a);
    getsockname(s, reinterpret_cast<sockaddr*>(&a), &len);
    return ntohs(a.ss_family == AF_INET6 ? reinterpret_cast<sockaddr_in6*>(&a)->sin6_port : reinterpret_cast<sockaddr_in*>(&a)->sin_port);
}

} // namespace

int main() {
    using namespace wsm::runtime;
    const PortRule ssh{false, 2222, 22, false}, udp_lan{true, 5000, 5001, true};

    // HMP lines on reims-ctl's netdev net0: loopback by default, 0.0.0.0 for LAN rules.
    CHECK(hostfwd_add_command(ssh) == "hostfwd_add net0 tcp:127.0.0.1:2222-:22");
    CHECK(hostfwd_add_command(udp_lan) == "hostfwd_add net0 udp:0.0.0.0:5000-:5001");
    CHECK(hostfwd_remove_command(ssh) == "hostfwd_remove net0 tcp:127.0.0.1:2222");
    CHECK(hostfwd_remove_command(udp_lan) == "hostfwd_remove net0 udp:0.0.0.0:5000");
    CHECK(hmp_json("hostfwd_add net0 tcp:127.0.0.1:2222-:22") ==
          R"({"arguments":{"command-line":"hostfwd_add net0 tcp:127.0.0.1:2222-:22"},"execute":"human-monitor-command"})");
    CHECK(hmp_reply_text(R"({"return": ""})") == std::string());
    CHECK(hmp_reply_text(R"({"return": "host forwarding rule for tcp:127.0.0.1:2222 removed\r\n"})") ==
          std::string("host forwarding rule for tcp:127.0.0.1:2222 removed\r\n"));
    CHECK(!hmp_reply_text(R"({"error": {"class": "GenericError", "desc": "x"}})"));
    CHECK(!hmp_reply_text("not json"));

    // Checks for a new rule, each with its own message.
    const auto all_free = [](const PortRule&) { return true; };
    const std::vector<PortRule> existing{ssh};
    const std::vector<uint16_t> automatic{3000};
    const auto err = [&](const PortRule& r, const PortProbe& free = nullptr) {
        return port_rule_error(r, existing, automatic, 2322, free ? free : PortProbe(all_free));
    };
    CHECK(err({false, 8080, 80, false}).empty());
    CHECK(err({true, 2222, 22, false}).empty());                            // UDP may share a TCP rule's port
    CHECK(err({true, 2322, 53, false}).empty());                            // the SSH forward is TCP: UDP on its port is fine (add and start agree)
    CHECK(err({false, 0, 80, false}) == "Ports are numbers from 1 to 65535.");
    CHECK(err({false, 80, 0, false}) == "Ports are numbers from 1 to 65535.");
    CHECK(err({false, 17621, 80, false}) == "Port 17621 is reserved for Quince's API. Choose another host port.");
    CHECK(err({true, 17622, 80, false}).find("reserved for Quince's file share") != std::string::npos);
    CHECK(err({false, 2322, 22, false}).find("reserved for macOS's SSH") != std::string::npos);
    CHECK(err({false, 54222, 22, false}).find("reserved for Quince's SSH ports") != std::string::npos);
    CHECK(err({true, 54321, 22, false}).find("reserved") != std::string::npos);
    CHECK(err({false, 54322, 22, false}).empty() && err({false, 54221, 22, false}).empty());
    CHECK(err({false, 2222, 23, false}) == "There is already a TCP rule for host port 2222.");
    CHECK(err({false, 3000, 3000, false}).find("forwarded from macOS automatically") != std::string::npos);
    CHECK(err({true, 3000, 3000, false}).empty());                          // localhost forwarding is TCP only
    CHECK(err({false, 8080, 80, false}, [](const PortRule& r) { return r.host_port != 8080; }) ==
          "Port 8080 is already in use on this computer. Close the program that uses it, or choose another host port.");
    {
        std::vector<PortRule> full;
        for (uint16_t p = 0; p < kMaxPortRules; ++p) full.push_back({false, static_cast<uint16_t>(20000 + p), 80, false});
        CHECK(port_rule_error({false, 9000, 80, false}, full, {}, 2322, all_free).find("at most 64") != std::string::npos);
    }

    // apply = add; QEMU's text is the error. A second apply first takes out the copy WSMac added
    // itself (so applying twice is safe); a forward WSMac did not add is never removed (GL1).
    std::vector<std::string> sent;
    bool reachable = true;
    std::string add_output;
    const Hmp hmp = [&](const std::string& line, std::string& out) {
        if (!reachable) return false;
        sent.push_back(line);
        out = line.rfind("hostfwd_add", 0) == 0 ? add_output : "host forwarding rule for x not found\r\n";
        return true;
    };
    std::vector<PortRule> applied;
    CHECK(apply_port_rule(ssh, hmp, all_free, applied) == std::string());
    CHECK((sent == std::vector<std::string>{"hostfwd_add net0 tcp:127.0.0.1:2222-:22"}));
    CHECK(applied.size() == 1);
    CHECK(apply_port_rule(ssh, hmp, all_free, applied) == std::string());
    CHECK((sent == std::vector<std::string>{"hostfwd_add net0 tcp:127.0.0.1:2222-:22", "hostfwd_remove net0 tcp:127.0.0.1:2222",
                                            "hostfwd_add net0 tcp:127.0.0.1:2222-:22"}));
    add_output = "Could not set up host forwarding rule 'tcp:127.0.0.1:2222-:22'\r\n";
    CHECK(apply_port_rule(ssh, hmp, all_free, applied) == std::string("Could not set up host forwarding rule 'tcp:127.0.0.1:2222-:22'"));
    CHECK(applied.empty());                                                 // WSMac's copy removed, QEMU refused the new one
    add_output.clear();
    sent.clear();
    CHECK(apply_port_rule(ssh, hmp, [](const PortRule&) { return false; }, applied) == std::string("host port 2222 is in use"));
    CHECK(sent.empty());                                                    // nothing of WSMac's to remove, never added on a busy port
    CHECK(remove_port_rule(ssh, hmp, applied) && sent.empty());             // not WSMac's forward: not removed
    reachable = false;
    CHECK(!apply_port_rule(ssh, hmp, all_free, applied));
    reachable = true;

    // The sync adds every rule once per QEMU process (a new one has none of them), and again to a new one.
    {
        PortRuleSync sync;
        std::vector<std::string> log;
        const auto rules = [&] { return std::vector<PortRule>{ssh, udp_lan}; };
        const auto logger = [&](const std::string& s) { log.push_back(s); };
        sent.clear();
        sync.tick(0, "a", 2322, rules, hmp, all_free, logger);
        CHECK(sent.empty());
        sync.tick(100, "a", 2322, rules, hmp, all_free, logger);
        CHECK((sent == std::vector<std::string>{"hostfwd_add net0 tcp:127.0.0.1:2222-:22", "hostfwd_add net0 udp:0.0.0.0:5000-:5001"}));
        CHECK((log == std::vector<std::string>{"rule tcp:2222:22 applied", "rule udp:5000:5001:lan applied"}));
        sync.tick(100, "a", 2322, rules, hmp, all_free, logger);
        CHECK(sent.size() == 2);                                            // same QEMU: nothing again
        reachable = false;
        sync.tick(200, "a", 2322, rules, hmp, all_free, logger);            // new QEMU, QMP not answering yet
        reachable = true;
        sync.tick(200, "a", 2322, rules, hmp, all_free, logger);
        CHECK(sent.size() == 4 && sent[2].rfind("hostfwd_add", 0) == 0);
        sync.tick(0, "a", 2322, rules, hmp, all_free, logger);              // stopped, then the same pid again
        sync.tick(200, "a", 2322, rules, hmp, all_free, logger);
        CHECK(sent.size() == 6);
    }
    {   // GL1: a QEMU that holds instance b's SSH forward (reims-ctl's command line) on 53222. A TCP
        // rule on that port is skipped and logged; no forward WSMac did not add is ever removed.
        std::vector<std::string> forwards{"tcp:127.0.0.1:53222"}, lines, log;
        const Hmp qemu = [&](const std::string& line, std::string& out) {
            lines.push_back(line);
            out.clear();
            std::string addr = line.substr(line.find(" net0 ") + 6);
            if (line.rfind("hostfwd_remove", 0) == 0) {
                const auto it = std::find(forwards.begin(), forwards.end(), addr);
                if (it != forwards.end()) forwards.erase(it);
                return true;
            }
            addr = addr.substr(0, addr.find('-'));
            if (std::find(forwards.begin(), forwards.end(), addr) != forwards.end()) out = "Could not set up host forwarding rule";
            else forwards.push_back(addr);
            return true;
        };
        PortRuleSync sync;
        sync.tick(300, "b", 53222, [] { return std::vector<PortRule>{{false, 53222, 80, false}, {true, 53222, 53, false}}; }, qemu,
                  all_free, [&](const std::string& s) { log.push_back(s); });
        CHECK(std::find(forwards.begin(), forwards.end(), "tcp:127.0.0.1:53222") != forwards.end());
        CHECK(std::none_of(lines.begin(), lines.end(), [](const std::string& l) { return l.rfind("hostfwd_remove", 0) == 0; }));
        CHECK((log == std::vector<std::string>{"rule tcp:53222:80 skipped: it is b's SSH port", "rule udp:53222:53 applied"}));
    }
    {   // GL1: a new instance's SSH port skips the host ports of TCP rules, which bind only while a QEMU runs.
        const auto tmp = std::filesystem::temp_directory_path() / ("quince-port-rules-" + std::to_string(getpid()));
        std::filesystem::create_directories(tmp / "runtime" / "reims-ctl" / "vms");
        setenv("XDG_CONFIG_HOME", tmp.c_str(), 1);
        std::filesystem::create_directories(tmp / "quince");
        std::ofstream(tmp / "quince" / "quince.conf", std::ios::binary) << "[ports]\nrules = tcp:" << wsm::product::kSshRangeFirst << ":80\n";
        if (!tcp_port_free(wsm::product::kSshRangeFirst)) std::cout << "port " << wsm::product::kSshRangeFirst << " busy: SSH port pick case skipped\n";
        else CHECK(instance_ssh_port(tmp.string(), *vm_paths(tmp, "b")) != wsm::product::kSshRangeFirst);
        std::error_code ec;
        std::filesystem::remove_all(tmp, ec);
    }

    {   // A hand-written rule on a reserved port is skipped at start, for either protocol (the same test as add); a UDP
        // rule on the instance's SSH port is not (its forward is TCP).
        std::vector<std::string> log;
        PortRuleSync sync;
        sync.tick(400, "a", 2322,
                  [] { return std::vector<PortRule>{{true, 54230, 53, false}, {false, 17621, 80, false}, {true, 2322, 53, false}, {false, 9000, 80, false}}; },
                  hmp, all_free, [&](const std::string& s) { log.push_back(s); });
        CHECK(log.size() == 4 && log[0].find("skipped: Port 54230 is reserved") != std::string::npos &&
              log[1].find("skipped: Port 17621 is reserved") != std::string::npos && log[2] == "rule udp:2322:53 applied" && log[3] == "rule tcp:9000:80 applied");
    }
    {   // Two writers of quince.conf (settings and ports routes) go through update_conf_file: neither loses the other's change.
        const auto dir = std::filesystem::temp_directory_path() / ("quince-conf-lock-" + std::to_string(getpid()));
        std::filesystem::create_directories(dir);
        const auto conf = dir / "quince.conf";
        const auto writer = [&](const char* section) {
            for (int i = 0; i < 150; ++i)
                CHECK_VOID(update_conf_file(conf, [&](std::string& text) {
                    text = set_wsmac_config_value(text, section, "k" + std::to_string(i), "v");
                    return true;
                }) == ConfResult::Saved);
        };
        std::thread a(writer, "network"), b(writer, "ports");
        a.join();
        b.join();
        std::string text;
        CHECK(read_conf_file(conf, text));
        for (int i = 0; i < 150; ++i)
            CHECK(text.find("k" + std::to_string(i) + " = v") != std::string::npos);
        CHECK(std::count(text.begin(), text.end(), '\n') >= 300 && text.find("[network]") != std::string::npos && text.find("[ports]") != std::string::npos);
        std::string refused_text;
        CHECK(update_conf_file(conf, [&](std::string& t) { refused_text = t; t += "junk"; return false; }) == ConfResult::Refused);
        CHECK(read_conf_file(conf, text) && text == refused_text);   // refused: nothing written
        std::filesystem::remove_all(dir);
    }

    // The probe: a UDP port held on [::1] or 127.0.0.1 only is busy (L-214 for UDP); a LAN rule
    // is busy when its loopback port is, so the wildcard is never bound here.
    for (int family : {AF_INET, AF_INET6}) {
        const int held = bind_loopback(family, SOCK_DGRAM, 0);
        if (held < 0 && family == AF_INET6) { std::cout << "no IPv6 loopback: [::1] case skipped\n"; continue; }
        CHECK(held >= 0);
        const uint16_t p = port_of(held);
        CHECK(!port_free(p, true));
        CHECK(!port_rule_free({true, p, 9, false}) && !port_rule_free({true, p, 9, true}));
        close(held);
        CHECK(port_free(p, true));
    }
    {   // a TCP holder does not make the UDP port busy
        const int tcp = bind_loopback(AF_INET, SOCK_STREAM, 0);
        CHECK(tcp >= 0);
        const uint16_t p = port_of(tcp);
        CHECK(!port_free(p) && port_free(p, true));
        CHECK(!port_rule_free({false, p, 9, false}) && !port_rule_free({false, p, 9, true}));   // a listener on 127.0.0.1 blocks a LAN rule too
        close(tcp);
    }

    std::cout << "wsmac_port_rules_tests passed\n";
    return 0;
}
