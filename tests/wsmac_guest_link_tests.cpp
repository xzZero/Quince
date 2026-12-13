// The headless guest link (I8): probe edges to any number of subscribers, the latest-state share
// mounter, the share mount through the fake ssh (the share token stays out of argv), and the
// interop token file.
#include "wsm/guest_link.hpp"
#include "wsm/host_proxy.hpp"
#include "wsm/interop_token.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using wsm::runtime::GuestLink;
using wsm::runtime::GuestSsh;
using wsm::runtime::ShareMounter;

namespace {

std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

template <class F> bool eventually(F f, std::chrono::milliseconds limit = 3s) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < end) {
        if (f()) return true;
        std::this_thread::sleep_for(5ms);
    }
    return f();
}

int64_t elapsed_ms(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
}

std::string args_of(const std::string& log) { return log.substr(0, log.find("--stdin--")); }

} // namespace

static int run(const fs::path& base) {
    setenv("QUINCE_ROOT", (base / "root").c_str(), 1);
    const GuestSsh some{"/usr/bin/ssh", base / "id", base / "kh", 2222, {}};

    {   // Edges: the probe goes 255, 0, 0, 255, ... Both subscribers see exactly {true, false}.
        std::atomic<int> calls{0};
        const int script[] = {255, 0, 0, 255};
        GuestLink link([&] { return std::optional<GuestSsh>(some); },
                       [&](const GuestSsh&) { const int i = calls++; return i < 4 ? script[i] : 255; }, 10ms);
        std::mutex mu;
        std::vector<bool> a, b;
        std::vector<bool> seen_connected;
        link.subscribe([&](bool up) { std::lock_guard<std::mutex> lk(mu); a.push_back(up); seen_connected.push_back(link.connected()); });
        link.subscribe([&](bool up) { std::lock_guard<std::mutex> lk(mu); b.push_back(up); });
        CHECK(!link.connected());
        link.start();
        CHECK(eventually([&] { return calls.load() >= 8; }));
        const auto t0 = std::chrono::steady_clock::now();
        link.stop();
        CHECK(elapsed_ms(t0) < 1000);
        std::lock_guard<std::mutex> lk(mu);
        CHECK((a == std::vector<bool>{true, false}) && (b == std::vector<bool>{true, false}));
        CHECK((seen_connected == std::vector<bool>{true, false}) && !link.connected());
        const std::string log = slurp(base / "root" / "logs" / "runtime.log");
        CHECK(log.find("guest up (probe exit 0)\n") != std::string::npos);
        CHECK(log.find("guest down (probe exit 255)\n") != std::string::npos);
    }

    {   // L-115: a down edge logs the probe's ssh stderr (its last 2 KiB, token-shaped parts redacted).
        std::atomic<int> calls{0};
        const std::string said = std::string(3000, '.') + "\nWARNING: REMOTE HOST IDENTIFICATION HAS CHANGED!\n"
                                 "http://10.0.2.2:17602/0123456789abcdef0123456789abcdef/x\n";
        GuestLink link([&] { return std::optional<GuestSsh>(some); },
                       [&](const GuestSsh&, std::string* err) { if (calls++ == 0) return 0; *err = said; return 255; }, 10ms);
        fs::remove(base / "root" / "logs" / "runtime.log");
        link.start();
        CHECK(eventually([&] { return calls.load() >= 3; }));
        link.stop();
        const std::string log = slurp(base / "root" / "logs" / "runtime.log");
        const auto at = log.find("guest down (probe exit 255); ssh said:\n");
        CHECK(at != std::string::npos && log.find("REMOTE HOST IDENTIFICATION HAS CHANGED!", at) != std::string::npos);
        CHECK(log.find("0123456789abcdef0123456789abcdef") == std::string::npos && log.find("/<redacted>/x") != std::string::npos);
        CHECK(log.size() - at < 2200);   // bounded
    }
    {   // guest_probe's stream buffer: a line over 2 KiB, split across chunks, holding a token. The
        // buffer is emptied mid-line; the rest of that line (the token's tail, too short to redact
        // once cut) must be dropped when it arrives, not kept as if it began a line.
        wsm::runtime::detail::LineTail t;
        t.append("first line\n");
        t.append(std::string(2100, '.'));                                   // no newline: emptied
        CHECK(t.text.empty() && t.skip_to_nl);
        t.append("/0123456789abcdef0123");                                  // still the same line
        t.append("456789abcdef/y\nWARNING: REMOTE HOST IDENTIFICATION HAS CHANGED!\n");
        CHECK(t.text == "WARNING: REMOTE HOST IDENTIFICATION HAS CHANGED!\n" && !t.skip_to_nl);
        t.append(std::string(2000, '-') + "\nlast\n");                     // a cut with a newline: whole lines
        CHECK(t.text.size() <= 2048 && t.text.back() == '\n' && t.text.find("WARNING") == std::string::npos);
    }
    {   // The 2 KiB cut falls inside a token: redacted before the cut, so no part of it is logged.
        std::atomic<int> calls{0};
        const std::string hex = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
        const std::string said = std::string(500, '-') + "\n/" + hex + "/y\n" + std::string(2000, '.') + "\n";
        GuestLink link([&] { return std::optional<GuestSsh>(some); },
                       [&](const GuestSsh&, std::string* err) { if (calls++ == 0) return 0; *err = said; return 255; }, 10ms);
        fs::remove(base / "root" / "logs" / "runtime.log");
        link.start();
        CHECK(eventually([&] { return calls.load() >= 3; }));
        link.stop();
        const std::string log = slurp(base / "root" / "logs" / "runtime.log");
        CHECK(log.find("ssh said:\n") != std::string::npos && log.find("....") != std::string::npos);
        CHECK(log.find("89abcdef0123") == std::string::npos);
    }

    {   // After unsubscribe that callback is never called again; the others still are.
        std::atomic<int> rc{255}, first{0}, second{0};
        GuestLink link([&] { return std::optional<GuestSsh>(some); }, [&](const GuestSsh&) { return rc.load(); }, 10ms);
        const uint64_t t1 = link.subscribe([&](bool) { ++first; });
        link.subscribe([&](bool) { ++second; });
        link.start();
        rc = 0;
        CHECK(eventually([&] { return second.load() == 1; }));
        link.unsubscribe(t1);
        rc = 255;
        CHECK(eventually([&] { return second.load() == 2; }));
        link.stop();
        CHECK(first.load() == 1);
    }

    {   // No ssh (no key yet, VM stopped): no probe and no edge.
        std::atomic<int> probes{0}, edges{0}, asked{0};
        GuestLink link([&] { ++asked; return std::optional<GuestSsh>(); }, [&](const GuestSsh&) { ++probes; return 0; }, 10ms);
        link.subscribe([&](bool) { ++edges; });
        link.start();
        CHECK(eventually([&] { return asked.load() >= 5; }));
        link.stop();
        CHECK(probes.load() == 0 && edges.load() == 0 && !link.connected());
    }

    {   // quiet_ms grows, and note_activity resets it.
        GuestLink link([] { return std::optional<GuestSsh>(); }, [](const GuestSsh&) { return 0; }, 10ms);
        std::this_thread::sleep_for(120ms);
        CHECK(link.quiet_ms() >= 100);
        link.note_activity();
        CHECK(link.quiet_ms() < 100);
    }

    {   // A probe that blocks 60 s: stop() still returns within period + 1 s.
        std::atomic<bool> in_probe{false};
        GuestLink link([&] { return std::optional<GuestSsh>(some); },
                       [&](const GuestSsh&) { in_probe = true; std::this_thread::sleep_for(60s); return 0; }, 10ms);
        link.start();
        CHECK(eventually([&] { return in_probe.load(); }));
        const auto t0 = std::chrono::steady_clock::now();
        link.stop();
        CHECK(elapsed_ms(t0) < 1010);
    }

    {   // ShareMounter: ten requests while a mount sleeps 50 ms: at most two mounts, the last
        // with the latest state.
        std::mutex mu;
        std::vector<bool> mounts;
        ShareMounter m([&](bool on) { { std::lock_guard<std::mutex> lk(mu); mounts.push_back(on); } std::this_thread::sleep_for(50ms); return true; },
                       [] { return false; });
        for (int i = 0; i < 10; ++i) m.request(i % 2 == 0);   // the last one is false
        std::this_thread::sleep_for(300ms);
        m.stop();
        std::lock_guard<std::mutex> lk(mu);
        CHECK(!mounts.empty() && mounts.size() <= 2 && mounts.back() == false);
    }
    {   // While skip() is true nothing mounts; once false the latest request runs.
        std::atomic<bool> busy{true};
        std::atomic<int> count{0};
        std::atomic<bool> last{false};
        ShareMounter m([&](bool on) { last = on; ++count; return true; }, [&] { return busy.load(); });
        m.request(false);
        m.request(true);
        std::this_thread::sleep_for(200ms);
        CHECK(count.load() == 0);
        busy = false;
        CHECK(eventually([&] { return count.load() == 1; }));
        m.stop();
        CHECK(count.load() == 1 && last.load());
    }
    {   // A failed mount (the guest setup timed out: Sonoma's sudo blocks for ~12 min after a first
        // boot) is tried again after each retry delay, then given up until the next request.
        std::atomic<int> count{0};
        ShareMounter m([&](bool) { ++count; return false; }, [] { return false; }, {10ms, 10ms});
        m.request(true);
        CHECK(eventually([&] { return count.load() == 3; }));
        std::this_thread::sleep_for(100ms);
        CHECK(count.load() == 3);
        m.request(true);   // a new connect edge starts the schedule again
        CHECK(eventually([&] { return count.load() == 6; }));
        m.stop();
    }
    {   // Success stops the retries; an unmount (false) is never retried.
        std::atomic<int> count{0};
        ShareMounter ok([&](bool) { ++count; return count.load() >= 2; }, [] { return false; }, {10ms, 10ms, 10ms});
        ok.request(true);
        CHECK(eventually([&] { return count.load() == 2; }));
        std::this_thread::sleep_for(100ms);
        CHECK(count.load() == 2);
        ok.stop();
        std::atomic<int> offs{0};
        ShareMounter off([&](bool) { ++offs; return false; }, [] { return false; }, {10ms});
        off.request(false);
        std::this_thread::sleep_for(100ms);
        CHECK(offs.load() == 1);
        off.stop();
    }
    {   // stop() during a retry wait returns at once.
        ShareMounter m([](bool) { return false; }, [] { return false; }, {10s});
        m.request(true);
        std::this_thread::sleep_for(50ms);
        const auto t0 = std::chrono::steady_clock::now();
        m.stop();
        CHECK(elapsed_ms(t0) < 500);
    }
    {   // abandon() (quinced's shutdown) never waits for a mount in flight. m is leaked on purpose,
        // as quinced _exits: the detached worker uses it after its mount returns. LeakSanitizer
        // reports this one ShareMounter: intended; suppress it there, never delete m here.
        static std::atomic<bool> in_mount{false};
        auto* m = new ShareMounter([](bool) { in_mount = true; std::this_thread::sleep_for(400ms); return true; }, [] { return false; });
        m->request(true);
        CHECK(eventually([&] { return in_mount.load(); }));
        const auto t0 = std::chrono::steady_clock::now();
        m->abandon();
        CHECK(elapsed_ms(t0) < 100);
    }

    {   // mount_guest_share through the fake: one "sh -s" whose stdin holds the mount lines.
        // The share URL (with its token) is never in argv.
        const std::string root = (base / "root").string();
        const fs::path home = base / "home";
        fs::create_directories(home / "Desktop");
        setenv("HOME", home.c_str(), 1);
        const fs::path kh = base / "known_hosts";
        { std::ofstream(kh) << "quince-guest ssh-ed25519 AAAA\n"; }   // pinned: no squat check
        const fs::path log = base / "fake-ssh.log";
        setenv("WSMAC_FAKE_SSH_LOG", log.c_str(), 1);
        setenv("WSMAC_FAKE_SSH_RC", "0", 1);
        const GuestSsh g{WSMAC_FAKE_SSH, base / "id", kh, 2422, {}};
        const std::string url = "http://10.0.2.2:17622/0123456789abcdef0123456789abcdef/";
        CHECK(wsm::runtime::mount_guest_share(root, g, url, true));
        const std::string seen = slurp(log);
        CHECK(seen.find("--stdin--") != std::string::npos);
        CHECK(args_of(seen).find("0123456789abcdef") == std::string::npos);
        const std::string first_stdin = seen.substr(seen.find("--stdin--"));
        CHECK(first_stdin.find("mount_webdav -S -v Quince '" + url + "' ~/Linux") != std::string::npos);
        CHECK(first_stdin.find("Linux Documents") != std::string::npos);
        CHECK(args_of(seen).find("arg:/bin/sh -s\n") != std::string::npos);
        // Then the guest setup (helpers, links, interop token) from the staged assets.
        CHECK(seen.find("WSMAC_TOKEN='") != std::string::npos);
        fs::remove(log);
        wsm::runtime::mount_guest_share(root, g, url, false);
        const std::string off = slurp(log);
        CHECK(off.find("umount \"$HOME/$m\"") != std::string::npos && off.find("mount_webdav") == std::string::npos);
        CHECK(off.find("0123456789abcdef") == std::string::npos);
        fs::remove(log);
        wsm::runtime::mount_guest_share(root, g, "http://x/'q", true);   // a quote never reaches the guest
        CHECK(!fs::exists(log));
        // Passwordless sudo: setup always gets the stored password first on stdin. Off leaves the marker
        // (Quince's commands keep sending it); on again removes it once plain sudo -n works.
        setenv("XDG_CONFIG_HOME", (base / "xdg").c_str(), 1);
        const fs::path marker = wsm::runtime::sudo_password_marker(root);
        fs::create_directories(marker.parent_path());
        { std::ofstream(marker.parent_path() / "password") << "pw secret"; }
        fs::permissions(marker.parent_path() / "password", fs::perms::owner_read | fs::perms::owner_write);
        fs::create_directories(wsm::runtime::wsmac_config_path().parent_path());
        { std::ofstream(wsm::runtime::wsmac_config_path()) << "[user]\npasswordlessSudo = false\n"; }
        fs::remove(log);
        CHECK(wsm::runtime::mount_guest_share(root, g, url, true));
        CHECK(fs::exists(marker) && slurp(log).find("--stdin--\n#pw secret\n") != std::string::npos);
        fs::remove(wsm::runtime::wsmac_config_path());
        setenv("WSMAC_FAKE_SSH_PROBE_RC", "1", 1);   // the file is not back yet: the marker stays
        CHECK(wsm::runtime::mount_guest_share(root, g, url, true));
        CHECK(fs::exists(marker));
        setenv("WSMAC_FAKE_SSH_PROBE_RC", "0", 1);
        fs::remove(log);
        CHECK(wsm::runtime::mount_guest_share(root, g, url, true));
        CHECK(!fs::exists(marker) && slurp(log).find("arg:/usr/bin/sudo -n -k /usr/bin/true\n") != std::string::npos);
        fs::remove(log);   // on, the file back: setup gets no password (the default never sends it)
        CHECK(wsm::runtime::mount_guest_share(root, g, url, true));
        CHECK(slurp(log).find("pw secret") == std::string::npos);
        // On, no marker (the host root purged after an off run), the file gone (the check answers 0): setup
        // fails without the password, then runs once more with it. No marker is left either way.
        const auto count = [](const std::string& s, const std::string& what) {
            size_t n = 0;
            for (size_t at = s.find(what); at != std::string::npos; at = s.find(what, at + 1)) ++n;
            return n;
        };
        const auto setup_runs = [](const std::string& s) {   // each ssh call's record that carries the setup
            std::vector<std::string> runs;
            for (size_t at = s.find("pid:"); at != std::string::npos;) {
                const size_t next = s.find("pid:", at + 1);
                const std::string r = s.substr(at, next == std::string::npos ? std::string::npos : next - at);
                if (r.find("WSMAC_TOKEN='") != std::string::npos) runs.push_back(r);
                at = next;
            }
            return runs;
        };
        setenv("WSMAC_FAKE_SSH_RC", "1", 1);
        setenv("WSMAC_FAKE_SSH_PROBE_RC", "0", 1);
        fs::remove(log);
        CHECK(!wsm::runtime::mount_guest_share(root, g, url, true));
        const std::string retried = slurp(log);
        CHECK(retried.find("arg:test ! -e /private/etc/sudoers.d/wsm && ! /usr/bin/sudo -n -k /usr/bin/true\n") != std::string::npos);
        const auto runs = setup_runs(retried);
        CHECK(runs.size() == 2 && runs[0].find("pw secret") == std::string::npos);
        CHECK(count(retried, "pw secret") == 1 && runs.size() == 2 && runs[1].find("--stdin--\n#pw secret\n") != std::string::npos);
        CHECK(!fs::exists(marker));
        // The file is there (the probe's, or changed by hand), or ssh is down: no retry, no password, no marker.
        for (const char* rc : {"1", "255"}) {
            setenv("WSMAC_FAKE_SSH_PROBE_RC", rc, 1);
            fs::remove(log);
            CHECK(!wsm::runtime::mount_guest_share(root, g, url, true));
            CHECK(!fs::exists(marker) && slurp(log).find("pw secret") == std::string::npos);
        }
        // runtime.log gets setup's warnings, and on failure its last line: ssh's own error for a 255.
        const fs::path rlog = fs::path(root) / "logs" / "runtime.log";
        fs::remove(rlog);
        setenv("WSMAC_FAKE_SSH_RC", "255", 1);
        setenv("WSMAC_FAKE_SSH_STDOUT", "wsmac-guest-setup: warning: passwordless sudo kept\n", 1);
        setenv("WSMAC_FAKE_SSH_STDERR", "kex_exchange_identification: read: Connection reset by peer\n", 1);
        CHECK(!wsm::runtime::mount_guest_share(root, g, url, true));
        const std::string rl = slurp(rlog);
        CHECK(rl.find("wsmac-guest-setup: warning: passwordless sudo kept\n") != std::string::npos);
        CHECK(rl.find("Guest setup said: kex_exchange_identification: read: Connection reset by peer\n") != std::string::npos);
        unsetenv("WSMAC_FAKE_SSH_STDOUT");
        unsetenv("WSMAC_FAKE_SSH_STDERR");
        setenv("WSMAC_FAKE_SSH_RC", "0", 1);
        unsetenv("WSMAC_FAKE_SSH_PROBE_RC");
        unsetenv("XDG_CONFIG_HOME");
        setenv("WSMAC_FAKE_SSH_RC", "1", 1);   // the guest setup fails: the caller is told, to try again
        CHECK(!wsm::runtime::mount_guest_share(root, g, url, true));
        setenv("WSMAC_FAKE_SSH_RC", "0", 1);
        unsetenv("WSMAC_FAKE_SSH_LOG");
    }

    {   // guest_probe: "true" without stdin; never with the share token.
        const fs::path kh = base / "known_hosts";
        const fs::path log = base / "probe.log";
        setenv("WSMAC_FAKE_SSH_LOG", log.c_str(), 1);
        setenv("WSMAC_FAKE_SSH_PROBE_RC", "255", 1);
        const GuestSsh g{WSMAC_FAKE_SSH, base / "id", kh, 2422, {}};
        CHECK(wsm::runtime::guest_probe(g) == 255);
        const std::string seen = slurp(log);
        CHECK(seen.find("arg:-n\n") != std::string::npos && seen.find("arg:true\n--end--") != std::string::npos);
        setenv("WSMAC_FAKE_SSH_STDERR", "WARNING: REMOTE HOST IDENTIFICATION HAS CHANGED!\n", 1);   // L-115
        std::string err;
        CHECK(wsm::runtime::guest_probe(g, &err) == 255 && err == "WARNING: REMOTE HOST IDENTIFICATION HAS CHANGED!\n");
        unsetenv("WSMAC_FAKE_SSH_STDERR");
        unsetenv("WSMAC_FAKE_SSH_PROBE_RC");
        unsetenv("WSMAC_FAKE_SSH_LOG");
    }

    {   // The interop token: 0600, stable, a planted symlink gives a fresh regular file, a 0644
        // token is replaced.
        const std::string root = (base / "tok").string();
        const fs::path path = fs::path(root) / "runtime" / "config" / "interop-token";
        const std::string t1 = wsm::runtime::load_or_create_interop_token(root);
        CHECK(t1.size() == 32 && t1.find_first_not_of("0123456789abcdef") == std::string::npos);
        struct stat st{};
        CHECK(::lstat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0600);
        CHECK(wsm::runtime::load_or_create_interop_token(root) == t1);
        CHECK(slurp(path) == t1);

        fs::permissions(path, fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read | fs::perms::others_read);
        const std::string t2 = wsm::runtime::load_or_create_interop_token(root);
        CHECK(t2.size() == 32 && t2 != t1);
        CHECK(::lstat(path.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);

        const fs::path target = base / "planted-target";
        { std::ofstream(target) << "fedcba9876543210fedcba9876543210"; }
        fs::remove(path);
        fs::create_symlink(target, path);
        const std::string t3 = wsm::runtime::load_or_create_interop_token(root);
        CHECK(t3.size() == 32 && t3 != "fedcba9876543210fedcba9876543210");
        CHECK(::lstat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0600);
        CHECK(slurp(target) == "fedcba9876543210fedcba9876543210");   // never followed

        { std::ofstream(path, std::ios::trunc) << "not a token"; }
        fs::permissions(path, fs::perms::owner_read | fs::perms::owner_write);
        const std::string t4 = wsm::runtime::load_or_create_interop_token(root);
        CHECK(t4.size() == 32 && t4 != t3 && slurp(path) == t4);
    }
    return 0;
}

int main() {
    wsm::runtime::set_default_gsettings_runner([](const std::vector<std::string>&) { return std::string(); });   // N2: never the real dconf
    const fs::path base = fs::temp_directory_path() / ("wsmac-guest-link-" + std::to_string(::getpid()));
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base);
    const int rc = run(base);
    fs::remove_all(base, ec);
    if (rc == 0) std::cout << "wsmac_guest_link_tests passed\n";
    return rc;
}
