// wsmac --integrate (P2 F2) on temp copies only: the ssh config block and the Windows Terminal
// fragment, with --remove giving back the original bytes; and the --ssh-proxy relay against a
// local echo server on an ephemeral port. The real %LOCALAPPDATA% and ~/.ssh are never touched.
#include "wsmac/cli.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <string>
#include <thread>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;

namespace {

std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}
void spit(const fs::path& p, const std::string& s) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << s;
}
size_t count(const std::string& s, const std::string& part) {
    size_t n = 0;
    for (size_t at = s.find(part); at != std::string::npos; at = s.find(part, at + 1)) ++n;
    return n;
}

} // namespace

static int integrate_tests(const fs::path& base) {
    wsmac::IntegratePaths p;
    p.ssh_config = base / "profile" / ".ssh" / "config";
    p.fragment = base / "local" / "Microsoft" / "Windows Terminal" / "Fragments" / "WSMac" / "wsmac.json";
    p.exe = base / "Program Files" / "WSMac" / "bin" / "wsmac.exe";
    p.key = base / "root" / "id_ed25519";
    p.known_hosts = base / "root" / "known_hosts";
    std::ostringstream err;

    // An existing CRLF config with another host: kept byte for byte, one block after two runs.
    const std::string original = "Host other\r\n    HostName example.org\r\n    User me\r\n";
    spit(p.ssh_config, original);
    CHECK(wsmac::integrate(p, err));
    CHECK(wsmac::integrate(p, err));
    std::string cfg = slurp(p.ssh_config);
    CHECK(cfg.find(original) != std::string::npos && cfg.size() > original.size());
    CHECK(cfg.find("Host wsmac") < cfg.find("Host other"));                                      // M3: before the first Host
    CHECK(count(cfg, "# >>> wsmac >>>") == 1 && count(cfg, "# <<< wsmac <<<") == 1);
    CHECK(cfg.find("Host wsmac\r\n") != std::string::npos);                                     // the file's own line ends
    CHECK(cfg.find("ProxyCommand \"" + p.exe.string() + "\" --ssh-proxy") != std::string::npos);
    CHECK(cfg.find("HostKeyAlias wsmac-guest") != std::string::npos);
    CHECK(cfg.find("UserKnownHostsFile \"" + p.known_hosts.string() + "\"") != std::string::npos);

    // The fragment: valid JSON, one profile, stable guid.
    const auto frag = nlohmann::json::parse(slurp(p.fragment), nullptr, false);
    CHECK(frag.is_object() && frag["profiles"].is_array() && frag["profiles"].size() == 1);
    const auto& profile = frag["profiles"][0];
    CHECK(profile["name"] == "WSMac (macOS)" && profile["commandline"] == "\"" + p.exe.string() + "\"");
    CHECK(profile["guid"] == wsmac::wsmac_profile_guid() && wsmac::wsmac_profile_guid() == wsmac::wsmac_profile_guid());
    CHECK(profile["guid"].get<std::string>().size() == 38 && profile["guid"].get<std::string>()[15] == '5');   // {...}, UUIDv5

    // --remove: the original bytes, the fragment gone.
    CHECK(wsmac::integrate_remove(p, err));
    CHECK(slurp(p.ssh_config) == original && !fs::exists(p.fragment));
    CHECK(wsmac::integrate_remove(p, err) && slurp(p.ssh_config) == original);                 // twice: harmless

    // No trailing newline, and a block written by hand edits after integrate: both survive.
    const std::string bare = "Host a\n    User b";
    spit(p.ssh_config, bare);
    CHECK(wsmac::integrate(p, err));
    CHECK(wsmac::integrate_remove(p, err) && slurp(p.ssh_config) == bare);
    CHECK(wsmac::integrate(p, err));
    { std::ofstream(p.ssh_config, std::ios::binary | std::ios::app) << "Host mine\n"; }
    CHECK(wsmac::integrate_remove(p, err));
    cfg = slurp(p.ssh_config);
    CHECK(cfg.find("Host mine\n") != std::string::npos && cfg.find("wsmac") == std::string::npos && cfg.rfind("Host a", 0) == 0);

    // No config before: integrate creates it, --remove deletes it again.
    fs::remove(p.ssh_config);
    CHECK(wsmac::integrate(p, err) && fs::exists(p.ssh_config));
    CHECK(wsmac::integrate_remove(p, err) && !fs::exists(p.ssh_config));
    for (const auto& e : fs::directory_iterator(p.ssh_config.parent_path())) {
        std::cerr << "left behind: " << e.path().string() << "\n";
        return 1;
    }

    // M3: global options stay first; a "Host *" that sets the same options comes after our block.
    const std::string star = "ServerAliveInterval 5\nInclude conf.d/*\nHost *\n    UserKnownHostsFile /dev/null\n    StrictHostKeyChecking no\n";
    spit(p.ssh_config, star);
    CHECK(wsmac::integrate(p, err));
    cfg = slurp(p.ssh_config);
    CHECK(cfg.rfind("ServerAliveInterval 5\n# >>> wsmac >>>\n", 0) == 0 && cfg.find("Host wsmac") < cfg.find("Include conf.d"));
    CHECK(wsmac::integrate_remove(p, err) && slurp(p.ssh_config) == star);

    // L10: a marker that is not at the start of a line is not WSMac's block.
    const std::string quoted = "# see '# >>> wsmac >>>' in the docs\nHost a\n";
    spit(p.ssh_config, quoted);
    CHECK(wsmac::integrate(p, err) && count(slurp(p.ssh_config), "\n# >>> wsmac >>>") == 1);
    CHECK(wsmac::integrate_remove(p, err) && slurp(p.ssh_config) == quoted);

    // L5: % in a path is written as %% (ssh expands %-tokens there).
    auto pct = p;
    pct.key = base / "100%" / "id";
    CHECK(wsmac::integrate(pct, err) && slurp(p.ssh_config).find("IdentityFile \"" + (base / "100%%" / "id").string() + "\"") != std::string::npos);
    CHECK(wsmac::integrate_remove(pct, err));

    // L-317: one "Host wsmac-<name>" per instance with that instance's key and known_hosts, and
    // "wsmac" for the default instance; each ProxyCommand names its instance.
    {
        auto multi = p;
        multi.instance = "sonoma-t";
        multi.key = base / "sonoma" / "id_ed25519";
        multi.known_hosts = base / "sonoma" / "known_hosts";
        multi.hosts = {{"wsmac-default", base / "root" / "id_ed25519", base / "root" / "known_hosts"},
                       {"sonoma-t", base / "sonoma" / "id_ed25519", base / "sonoma" / "known_hosts"},
                       {"not-set-up", {}, {}}};
        spit(p.ssh_config, original);
        CHECK(wsmac::integrate(multi, err));
        cfg = slurp(p.ssh_config);
        const auto host = [&cfg](const std::string& alias) {
            const size_t at = cfg.find("Host " + alias + "\r\n");
            if (at == std::string::npos) return std::string();
            return cfg.substr(at, cfg.find("Host ", at + 5) - at);
        };
        const std::string proxy = "ProxyCommand \"" + p.exe.string() + "\" --ssh-proxy ";
        const auto uses = [&](const std::string& block, const std::string& name, const fs::path& dir) {
            return block.find(proxy + name + "\r\n") != std::string::npos &&
                   block.find("IdentityFile \"" + (dir / "id_ed25519").string() + "\"") != std::string::npos &&
                   block.find("UserKnownHostsFile \"" + (dir / "known_hosts").string() + "\"") != std::string::npos;
        };
        CHECK(uses(host("wsmac"), "sonoma-t", base / "sonoma"));
        CHECK(uses(host("wsmac-sonoma-t"), "sonoma-t", base / "sonoma"));
        CHECK(uses(host("wsmac-wsmac-default"), "wsmac-default", base / "root"));
        CHECK(host("wsmac-not-set-up").empty());                                                  // no key: no entry
        CHECK(count(cfg, "# >>> wsmac >>>") == 1 && cfg.find("Host wsmac-sonoma-t") < cfg.find("Host other"));
        CHECK(wsmac::integrate_remove(multi, err) && slurp(p.ssh_config) == original);
    }

    // L4: no key, nothing written.
    auto nokey = p;
    nokey.key.clear();
    const std::string before = slurp(p.ssh_config);
    CHECK(!wsmac::integrate(nokey, err) && slurp(p.ssh_config) == before);

    // M2: an unreadable (here: locked) config is never overwritten, and neither is a link.
    spit(p.ssh_config, quoted);
    HANDLE lock = CreateFileW(p.ssh_config.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(lock != INVALID_HANDLE_VALUE);
    std::ostringstream locked_err;
    CHECK(!wsmac::integrate(p, locked_err) && locked_err.str().find("cannot read") != std::string::npos);
    CHECK(!wsmac::integrate_remove(p, locked_err));
    CloseHandle(lock);
    CHECK(slurp(p.ssh_config) == quoted && !fs::exists(p.ssh_config.wstring() + L".wsmac-backup"));
    const fs::path real = base / "real-config";
    spit(real, quoted);
    fs::remove(p.ssh_config);
    std::error_code lec;
    fs::create_symlink(real, p.ssh_config, lec);   // needs Developer Mode or admin rights
    if (lec) {
        std::cout << "symlink not available (" << lec.message() << "): the link case is skipped\n";
    } else {
        std::ostringstream link_err;
        CHECK(!wsmac::integrate(p, link_err) && link_err.str().find("is a link") != std::string::npos);
        CHECK(fs::is_symlink(p.ssh_config) && slurp(real) == quoted);
    }
    return 0;
}

static int relay_tests() {
    // An echo server on an ephemeral port: the relay copies 1 MiB in and the same 1 MiB back out.
    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0 && listen(listener, 1) == 0);
    int len = sizeof(addr);
    getsockname(listener, reinterpret_cast<sockaddr*>(&addr), &len);
    const uint16_t port = ntohs(addr.sin_port);
    std::thread echo([listener] {
        SOCKET c = accept(listener, nullptr, nullptr);
        char buf[65536];
        for (int n; (n = recv(c, buf, sizeof(buf), 0)) > 0;)
            for (int sent = 0; sent < n;) sent += send(c, buf + sent, n - sent, 0);
        shutdown(c, SD_SEND);
        closesocket(c);
    });

    std::string payload(1u << 20, '\0');
    for (size_t i = 0; i < payload.size(); ++i) payload[i] = static_cast<char>(i * 131 + 7);
    HANDLE in_r, in_w, out_r, out_w;
    CHECK(CreatePipe(&in_r, &in_w, nullptr, 0) && CreatePipe(&out_r, &out_w, nullptr, 0));
    std::thread writer([&] {
        DWORD n = 0;
        WriteFile(in_w, payload.data(), static_cast<DWORD>(payload.size()), &n, nullptr);
        CloseHandle(in_w);   // stdin closes: the relay ends
    });
    std::string got;
    std::thread reader([&] {
        char buf[65536];
        DWORD n = 0;
        while (ReadFile(out_r, buf, sizeof(buf), &n, nullptr) && n) got.append(buf, n);
    });
    const int rc = wsmac::relay_ssh(in_r, out_w, port);
    CloseHandle(out_w);
    writer.join();
    reader.join();
    echo.join();
    closesocket(listener);
    CloseHandle(in_r);
    CloseHandle(out_r);
    CHECK(rc == 0 && got == payload);

    // L-231: the guest closes first while ssh keeps stdin open. Win32-OpenSSH hands the
    // ProxyCommand an overlapped named pipe as stdin; the relay must still end soon.
    SOCKET closer = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in caddr{};
    caddr.sin_family = AF_INET;
    caddr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(bind(closer, reinterpret_cast<sockaddr*>(&caddr), sizeof(caddr)) == 0 && listen(closer, 1) == 0);
    len = sizeof(caddr);
    getsockname(closer, reinterpret_cast<sockaddr*>(&caddr), &len);
    std::thread close_first([closer] {
        SOCKET c = accept(closer, nullptr, nullptr);
        send(c, "bye", 3, 0);
        closesocket(c);
    });
    const std::wstring pipe_name = L"\\\\.\\pipe\\wsmac-relay-test-" + std::to_wstring(GetCurrentProcessId());
    HANDLE ssh_end = CreateNamedPipeW(pipe_name.c_str(), PIPE_ACCESS_OUTBOUND | FILE_FLAG_OVERLAPPED,
                                      PIPE_TYPE_BYTE | PIPE_WAIT, 1, 4096, 4096, 0, nullptr);
    HANDLE proxy_in = CreateFileW(pipe_name.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    CHECK(ssh_end != INVALID_HANDLE_VALUE && proxy_in != INVALID_HANDLE_VALUE);
    HANDLE o_r, o_w;
    CHECK(CreatePipe(&o_r, &o_w, nullptr, 0));
    int closed_rc = -1;
    std::thread relay([&] { closed_rc = wsmac::relay_ssh(proxy_in, o_w, ntohs(caddr.sin_port)); });
    const bool ended = WaitForSingleObject(relay.native_handle(), 10000) == WAIT_OBJECT_0;
    CloseHandle(ssh_end);   // ssh going away frees a stuck relay, so the test itself never hangs
    relay.join();
    close_first.join();
    closesocket(closer);
    CloseHandle(o_w);
    char got_bye[8] = {};
    DWORD nb = 0;
    ReadFile(o_r, got_bye, sizeof(got_bye), &nb, nullptr);
    CloseHandle(o_r);
    CloseHandle(proxy_in);
    CHECK(ended && closed_rc == 0 && std::string(got_bye, nb) == "bye");

    // Nothing listening: 255, as ssh would report.
    HANDLE a, b;
    CHECK(CreatePipe(&a, &b, nullptr, 0));
    CHECK(wsmac::relay_ssh(a, b, port) == 255);
    CloseHandle(a);
    CloseHandle(b);
    return 0;
}

// F2 incident: a T2 run with a temp USERPROFILE still wrote the real ~/.ssh/config, because the
// known folders ignore USERPROFILE. WSMAC_TEST_PROFILE_DIR must win, and every path integrate
// writes must lie under it (checked by path, so the real profile is never read or written).
static int profile_override_tests(const fs::path& base) {
    const fs::path fake = base / "fake-profile";
    const auto under_fake = [&](const fs::path& x) {
        const auto rel = x.lexically_relative(fake);
        return !rel.empty() && *rel.begin() != "..";
    };
    std::ostringstream err;
    CHECK(SetEnvironmentVariableW(L"WSMAC_TEST_PROFILE_DIR", fake.c_str()));
    auto p = wsmac::integrate_paths((base / "root").string(), base / "wsmac.exe", err);
    CHECK(p && p->ssh_config == fake / ".ssh" / "config");
    CHECK(p->fragment == fake / "AppData" / "Local" / "Microsoft" / "Windows Terminal" / "Fragments" / "WSMac" / "wsmac.json");
    p->key = base / "root" / "id_ed25519";   // no setup in a test root: give integrate a key
    p->known_hosts = base / "root" / "known_hosts";
    CHECK(wsmac::integrate(*p, err) && fs::exists(p->ssh_config) && fs::exists(p->fragment));
    CHECK(under_fake(p->ssh_config) && under_fake(p->fragment) && fs::exists(fake / ".ssh" / "config.wsmac-none"));
    CHECK(wsmac::integrate_remove(*p, err) && !fs::exists(p->ssh_config) && !fs::exists(p->fragment));

    {   // L-317: every set-up instance of the data root gets an entry; "wsmac" follows the default.
        const fs::path root = base / "root2";
        const fs::path def_guest = root / "runtime" / "config" / "guest";
        const fs::path son_guest = root / "runtime" / "config" / "instances" / "sonoma-t" / "guest";
        spit(def_guest / "id_ed25519", "tahoe key");
        spit(son_guest / "id_ed25519", "sonoma key");
        fs::create_directories(root / "runtime" / "config" / "instances" / "empty-1");   // not set up: no key
        spit(root / "runtime" / "config" / "default-instance", "sonoma-t\n");
        const auto q = wsmac::integrate_paths(root.string(), base / "wsmac.exe", err);
        CHECK(q && q->instance == "sonoma-t" && q->key == son_guest / "id_ed25519" && q->known_hosts == son_guest / "known_hosts");
        CHECK(q->hosts.size() == 2);
        CHECK(q->hosts[0].instance == "wsmac-default" && q->hosts[0].key == def_guest / "id_ed25519" &&
              q->hosts[0].known_hosts == def_guest / "known_hosts");
        CHECK(q->hosts[1].instance == "sonoma-t" && q->hosts[1].key == son_guest / "id_ed25519");
    }

    // A relative override is refused, not resolved against the current folder.
    CHECK(SetEnvironmentVariableW(L"WSMAC_TEST_PROFILE_DIR", L"rel/profile"));
    std::ostringstream rel_err;
    CHECK(!wsmac::integrate_paths((base / "root").string(), base / "wsmac.exe", rel_err) && !rel_err.str().empty());

    // Unset: the known folder again, not the override.
    CHECK(SetEnvironmentVariableW(L"WSMAC_TEST_PROFILE_DIR", nullptr));
    const auto real = wsmac::integrate_paths((base / "root").string(), base / "wsmac.exe", err);
    CHECK(real && !under_fake(real->ssh_config));
    return 0;
}

int main() {
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;
    const fs::path base = fs::temp_directory_path() / ("wsmac-integrate-" + std::to_string(GetCurrentProcessId()));
    std::error_code ec;
    fs::remove_all(base, ec);
    int rc = integrate_tests(base);
    if (rc == 0) rc = profile_override_tests(base);
    fs::remove_all(base, ec);
    if (rc == 0) rc = relay_tests();
    WSACleanup();
    if (rc == 0) std::cout << "wsmac_integrate_tests passed\n";
    return rc;
}
