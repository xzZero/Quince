// Golden strings for the guest command wrapper: quoting, exit-code handling and the stop command.
#include "wsmac/cli.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <regex>
#include <stdexcept>
#include <string>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace {

const std::string kId = "0123456789abcdef";
const std::string kHead =
    "trap 'true' INT TERM; printf %s $$ > /tmp/wsmac-run-0123456789abcdef.pid; "
    "wsmac_pp=$PPID; ( while kill -0 $wsmac_pp 2>/dev/null; do sleep 1; done; kill -HUP -- -$$ ) "
    "</dev/null >/dev/null 2>&1 & wsmac_wd=$!; "
    "export LANG=en_US.UTF-8; ";
const std::string kTail = "; rc=$?; kill $wsmac_wd 2>/dev/null; rm -f /tmp/wsmac-run-0123456789abcdef.pid; exit $rc";

wsmac::RemoteSpec spec(std::vector<std::string> words) {
    wsmac::RemoteSpec s;
    s.run_id = kId;
    s.guest_cwd = "~";
    s.words = std::move(words);
    return s;
}

bool throws_invalid(const wsmac::RemoteSpec& s) {
    try { wsmac::build_remote_command(s); } catch (const std::invalid_argument&) { return true; }
    return false;
}

// Pipe-mode survivor (L-222): the generated wrapper, with sh for /bin/zsh -l, runs "sleep 300"
// under a fake sshd (a bash). Killing the fake sshd (quince and ssh hard-killed, so the guest
// sshd exits) must end the command's whole process group within a few seconds.
int pipe_watchdog_test(const std::string& bash) {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("quince-watchdog-" + std::to_string(getpid()));
    fs::create_directories(dir);
    auto s = spec({"sleep", "300"});
    s.run_id = "feedfacecafe0001";
    std::string wrapper = wsmac::build_remote_command(s);
    const auto zsh = wrapper.find("/bin/zsh -l");
    CHECK(zsh != std::string::npos);
    wrapper.replace(zsh, 11, "sh");
    std::ofstream(dir / "wrapper.sh", std::ios::binary) << wrapper << "\n";
    // Prints the size of the wrapper's process group (pgid == wrapper pid under set -m).
    std::ofstream(dir / "harness.sh", std::ios::binary) << R"sh(set -m
cd "$(dirname "$0")"
group() { ps -eo pgid= | awk -v g="$1" '$1 == g' | wc -l; }
bash -c 'set -m; bash ./wrapper.sh & echo $! > wrapper.pid; wait' &
sshd=$!
for i in $(seq 50); do [ -s wrapper.pid ] && break; sleep 0.1; done
w=$(cat wrapper.pid); sleep 1
before=$(group "$w")
kill -9 "$sshd"
after=1
for i in $(seq 10); do after=$(group "$w"); [ "$after" -eq 0 ] && break; sleep 1; done
kill -9 -- -"$w" 2>/dev/null
rm -f /tmp/wsmac-run-feedfacecafe0001.pid
echo "before=$before after=$after"
[ "$before" -ge 2 ] && [ "$after" -eq 0 ]
)sh";
    const std::string cmd = "'" + bash + "' '" + (dir / "harness.sh").string() + "' </dev/null";
    const int st = std::system(cmd.c_str());
    std::error_code ec;
    fs::remove_all(dir, ec);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    return 0;
}

// The wrapper's own quoting: Q() is an independent copy of the POSIX single-quote rule.
std::string Q(const std::string& t) {
    std::string r = "'";
    for (char c : t) r += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return r + "'";
}
} // namespace

int main(int argc, char** argv) {
    using wsmac::build_remote_command;

    // Without a bash (argv[1] unset) only the golden strings below run.
    if (argc > 1 && pipe_watchdog_test(argv[1]) != 0) return 1;

    // Default form: words joined with single spaces, interpreted by the guest login shell.
    CHECK(build_remote_command(spec({"uname", "-a"})) == kHead + "/bin/zsh -l -c 'uname -a'" + kTail);

    // No quoted-word rule (POSIX argv cannot show it): the words are joined as they are.
    CHECK(build_remote_command(spec({"echo", "$HOME", "*.txt", "a;b"})) == kHead + "/bin/zsh -l -c 'echo $HOME *.txt a;b'" + kTail);

    // -e: no shell interpretation, each word quoted on its own.
    auto e = spec({"ls", "a b"});
    e.exec = true;
    CHECK(build_remote_command(e) == kHead + "/bin/zsh -l -c 'exec -- \"$0\" \"$@\"' 'ls' 'a b'" + kTail);   // L7: a word like -x is no exec option

    // -u root
    auto u = spec({"id"});
    u.user = "root";
    // L1: sudo resets the environment, so LANG and QUINCEENV's variables are set again inside, through env.
    CHECK(build_remote_command(u) == kHead + "sudo -n -H -u 'root' /usr/bin/env 'LANG=en_US.UTF-8' /bin/zsh -l -c 'id'" + kTail);
    u.env = {{"FOO", "a b"}, {"LANG", "de_DE.UTF-8"}};
    CHECK(build_remote_command(u) == kHead + "export FOO='a b'; export LANG='de_DE.UTF-8'; sudo -n -H -u 'root' "
          "/usr/bin/env 'LANG=en_US.UTF-8' 'FOO=a b' 'LANG=de_DE.UTF-8' /bin/zsh -l -c 'id'" + kTail);
    // The same name twice (proxy env, then QUINCEENV): kept in order, so the later one wins in both
    // the exports and sudo's env.
    u.env = {{"http_proxy", "http://p:1"}, {"http_proxy", "http://q:2"}};
    CHECK(build_remote_command(u) == kHead + "export http_proxy='http://p:1'; export http_proxy='http://q:2'; sudo -n -H -u 'root' "
          "/usr/bin/env 'LANG=en_US.UTF-8' 'http_proxy=http://p:1' 'http_proxy=http://q:2' /bin/zsh -l -c 'id'" + kTail);

    // No words: interactive login shell (also with -e).
    CHECK(build_remote_command(spec({})) == kHead + "/bin/zsh -l" + kTail);
    auto ee = spec({});
    ee.exec = true;
    CHECK(build_remote_command(ee) == kHead + "/bin/zsh -l" + kTail);

    // Empty cwd = home, same as "~": no cd at all.
    auto home = spec({"pwd"});
    home.guest_cwd.clear();
    CHECK(build_remote_command(home) == build_remote_command(spec({"pwd"})));

    // Command substitution stays inside the one quoted -c word.
    CHECK(build_remote_command(spec({"echo", "$(id)"})) == kHead + "/bin/zsh -l -c 'echo $(id)'" + kTail);
    // Quotes, backticks, ; and newline in words.
    CHECK(build_remote_command(spec({"echo", "a'b", "`x`;\n\"y\""})) ==
          kHead + "/bin/zsh -l -c 'echo a'\\''b `x`;\n\"y\"'" + kTail);

    // cwd with a quote and with a newline: quoted in both the cd and the message.
    // L-225: a /Volumes/<share> folder first waits (at most 180 s, Ctrl+C ends it) for the share's
    // link, which appears minutes after the guest connects; a missing folder in a present share
    // fails at once.
    auto c = spec({"pwd"});
    c.guest_cwd = "/Volumes/C/a'b";
    CHECK(build_remote_command(c) == kHead +
          "cd -- '/Volumes/C/a'\\''b' 2>/dev/null || { wsmac_n=0; while [ ! -e '/Volumes/C' ] && [ $wsmac_n -lt 180 ]; do "
          "[ $wsmac_n -eq 0 ] && printf 'quince: waiting for the shared folder %s\\n' '/Volumes/C' >&2; sleep 1 || break; "
          "wsmac_n=$((wsmac_n+1)); done; cd -- '/Volumes/C/a'\\''b' 2>/dev/null; } || { printf 'quince: cannot cd to %s; using home\\n' "
          "'/Volumes/C/a'\\''b' >&2; cd; }; /bin/zsh -l -c 'pwd'" + kTail);
    c.guest_cwd = "/Volumes/Share";   // the share root itself
    CHECK(build_remote_command(c).find("while [ ! -e '/Volumes/Share' ]") != std::string::npos);
    c.guest_cwd = "/Volumes/";        // no share name: nothing to wait for
    CHECK(build_remote_command(c).find("wsmac_n") == std::string::npos);
    c.guest_cwd = "/tmp/x\n$(id)";
    CHECK(build_remote_command(c) == kHead +
          "cd -- '/tmp/x\n$(id)' 2>/dev/null || { printf 'quince: cannot cd to %s; using home\\n' "
          "'/tmp/x\n$(id)' >&2; cd; }; /bin/zsh -l -c 'pwd'" + kTail);
    // L-223: "~/dir" starts in the home folder; only the rest is quoted, so ~ expands.
    c.guest_cwd = "~/dev server";
    CHECK(build_remote_command(c) == kHead +
          "cd -- ~/'dev server' 2>/dev/null || { printf 'quince: cannot cd to %s; using home\\n' "
          "'~/dev server' >&2; cd; }; /bin/zsh -l -c 'pwd'" + kTail);

    // Env values are quoted; LANG from env comes after the default and wins.
    auto v = spec({"env"});
    v.env = {{"FOO", "x'; rm -rf ~; '"}, {"LANG", "de_DE.UTF-8"}};
    CHECK(build_remote_command(v) == kHead +
          "export FOO='x'\\''; rm -rf ~; '\\'''; export LANG='de_DE.UTF-8'; /bin/zsh -l -c 'env'" + kTail);

    // A user name with shell syntax stays quoted.
    auto q = spec({"id"});
    q.user = "a;b";
    CHECK(build_remote_command(q) == kHead + "sudo -n -H -u 'a;b' /usr/bin/env 'LANG=en_US.UTF-8' /bin/zsh -l -c 'id'" + kTail);

    // Invalid input is rejected.
    for (const char* name : {"A-B", "", "1A", "A B", "A=B"}) {
        auto bad = spec({"env"});
        bad.env = {{name, "x"}};
        CHECK(throws_invalid(bad));
    }
    for (const char* id : {"", "ab;rm", "AB12", "0123456789abcdef0"}) {
        auto bad = spec({"id"});
        bad.run_id = id;
        CHECK(throws_invalid(bad));
    }
    auto nul = spec({std::string("a\0b", 3)});
    CHECK(throws_invalid(nul));

    // Non-ASCII passes through unchanged.
    CHECK(build_remote_command(spec({"echo", "\xC3\xBC"})) == kHead + "/bin/zsh -l -c 'echo \xC3\xBC'" + kTail);

    // Review Focus 2: hostile words stay inside one Q() after -c, or are one Q() word with -e.
    for (const char* w : {"$(id)", "`id`", "a;b", "a\"b", "a'b", "a\nb", "\xC3\xBC"}) {
        CHECK(build_remote_command(spec({"echo", w})) == kHead + "/bin/zsh -l -c " + Q(std::string("echo ") + w) + kTail);
        auto ex = spec({"echo", w});
        ex.exec = true;
        CHECK(build_remote_command(ex) == kHead + "/bin/zsh -l -c 'exec -- \"$0\" \"$@\"' 'echo' " + Q(w) + kTail);
    }
    // Env value with shell syntax.
    auto ev = spec({"env"});
    ev.env = {{"A", "`id`"}};
    CHECK(build_remote_command(ev) == kHead + "export A='`id`'; /bin/zsh -l -c 'env'" + kTail);

    // new_run_id: 16 lowercase hex chars, fresh each call.
    const std::string id1 = wsmac::new_run_id(), id2 = wsmac::new_run_id();
    CHECK(std::regex_match(id1, std::regex("^[0-9a-f]{16}$")));
    CHECK(id1 != id2);

    CHECK(wsmac::pidfile_path("ab12") == "/tmp/wsmac-run-ab12.pid");
    CHECK(wsmac::stop_command("ab12", 2) ==
          "p=$(cat /tmp/wsmac-run-ab12.pid 2>/dev/null) && kill -2 -- -$p 2>/dev/null; true");
    CHECK(wsmac::stop_command("ab12", 15) ==
          "p=$(cat /tmp/wsmac-run-ab12.pid 2>/dev/null) && kill -15 -- -$p 2>/dev/null; true");
    bool bad_sig = false;
    try { wsmac::stop_command("ab12", 9); } catch (const std::invalid_argument&) { bad_sig = true; }
    CHECK(bad_sig);

    std::cout << "wsmac_remote_command_tests: ok\n";
    return 0;
}
