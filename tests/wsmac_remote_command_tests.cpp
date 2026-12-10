// Golden strings for the guest command wrapper: quoting, exit-code handling and the stop command.
#include "wsmac/cli.hpp"

#include <windows.h>

#include <filesystem>
#include <fstream>

#include <iostream>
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
// under a fake sshd in Git Bash. Killing the fake sshd (wsmac.exe and ssh.exe hard-killed, so the
// guest sshd exits) must end the command's whole process group within a few seconds.
int pipe_watchdog_test(const std::wstring& bash) {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("wsmac-watchdog-" + std::to_string(GetCurrentProcessId()));
    fs::create_directories(dir);
    auto s = spec({"sleep", "300"});
    s.run_id = "feedfacecafe0001";
    std::string wrapper = wsmac::build_remote_command(s);
    const auto zsh = wrapper.find("/bin/zsh -l");
    CHECK(zsh != std::string::npos);
    wrapper.replace(zsh, 11, "sh");
    std::ofstream(dir / "wrapper.sh", std::ios::binary) << wrapper << "\n";
    // ps rows: PID PPID PGID ..., with an optional status letter first. Prints the group's size.
    std::ofstream(dir / "harness.sh", std::ios::binary) << R"sh(set -m
cd "$(dirname "$0")"
group() { ps | awk -v g="$1" '{ o = ($1 ~ /^[0-9]+$/) ? 0 : 1 } $(3+o) == g' | wc -l; }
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
    std::wstring cmd = L"\"" + bash + L"\" \"" + (dir / "harness.sh").wstring() + L"\"";
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    CHECK(CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi));
    CHECK(WaitForSingleObject(pi.hProcess, 60000) == WAIT_OBJECT_0);
    DWORD rc = 1;
    GetExitCodeProcess(pi.hProcess, &rc);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    std::error_code ec;
    fs::remove_all(dir, ec);
    CHECK(rc == 0);
    return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    using wsmac::build_remote_command;

    // Without a bash (WSM_TEST_BASH unset) only the golden strings below run.
    if (argc > 1 && pipe_watchdog_test(argv[1]) != 0) return 1;


    // Default form: words joined with single spaces, interpreted by the guest login shell.
    CHECK(build_remote_command(spec({"uname", "-a"})) == kHead + "/bin/zsh -l -c 'uname -a'" + kTail);

    // The user's quoting survives, as with wsl.exe: a word quoted on the Windows command line
    // reaches the guest shell as one literal word; an unquoted one is interpreted ($HOME, *.txt, ;).
    auto sq = spec({"sh", "-c", "umask 077; cat > f"});
    sq.quoted = {false, false, true};
    CHECK(build_remote_command(sq) == kHead + R"(/bin/zsh -l -c 'sh -c '\''umask 077; cat > f'\''')" + kTail);
    auto lit = spec({"echo", "$HOME", "*.txt", "a;b", "$HOME *.txt", R"(it's "q")"});
    lit.quoted = {false, false, false, false, true, true};
    CHECK(build_remote_command(lit) == kHead +
          R"(/bin/zsh -l -c 'echo $HOME *.txt a;b '\''$HOME *.txt'\'' '\''it'\''\'\'''\''s "q"'\''')" + kTail);
    auto bad_len = spec({"echo", "x"});
    bad_len.quoted = {true};   // not one flag per word: ignored, the words are joined as they are
    CHECK(build_remote_command(bad_len) == kHead + "/bin/zsh -l -c 'echo x'" + kTail);

    // -e: no shell interpretation, each word quoted on its own.
    auto e = spec({"ls", "a b"});
    e.exec = true;
    CHECK(build_remote_command(e) == kHead + "/bin/zsh -l -c 'exec -- \"$0\" \"$@\"' 'ls' 'a b'" + kTail);   // L7: a word like -x is no exec option

    // -u root
    auto u = spec({"id"});
    u.user = "root";
    // L1: sudo resets the environment, so LANG and WSMACENV are set again inside, through env.
    CHECK(build_remote_command(u) == kHead + "sudo -n -H -u 'root' /usr/bin/env 'LANG=en_US.UTF-8' /bin/zsh -l -c 'id'" + kTail);
    u.env = {{"FOO", "a b"}, {"LANG", "de_DE.UTF-8"}};
    CHECK(build_remote_command(u) == kHead + "export FOO='a b'; export LANG='de_DE.UTF-8'; sudo -n -H -u 'root' "
          "/usr/bin/env 'LANG=en_US.UTF-8' 'FOO=a b' 'LANG=de_DE.UTF-8' /bin/zsh -l -c 'id'" + kTail);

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
          "[ $wsmac_n -eq 0 ] && printf 'wsmac: waiting for the shared folder %s\\n' '/Volumes/C' >&2; sleep 1 || break; "
          "wsmac_n=$((wsmac_n+1)); done; cd -- '/Volumes/C/a'\\''b' 2>/dev/null; } || { printf 'wsmac: cannot cd to %s; using home\\n' "
          "'/Volumes/C/a'\\''b' >&2; cd; }; /bin/zsh -l -c 'pwd'" + kTail);
    c.guest_cwd = "/Volumes/Share";   // the share root itself
    CHECK(build_remote_command(c).find("while [ ! -e '/Volumes/Share' ]") != std::string::npos);
    c.guest_cwd = "/Volumes/";        // no share name: nothing to wait for
    CHECK(build_remote_command(c).find("wsmac_n") == std::string::npos);
    c.guest_cwd = "/tmp/x\n$(id)";
    CHECK(build_remote_command(c) == kHead +
          "cd -- '/tmp/x\n$(id)' 2>/dev/null || { printf 'wsmac: cannot cd to %s; using home\\n' "
          "'/tmp/x\n$(id)' >&2; cd; }; /bin/zsh -l -c 'pwd'" + kTail);
    // L-223: "~/dir" starts in the home folder; only the rest is quoted, so ~ expands.
    c.guest_cwd = "~/dev server";
    CHECK(build_remote_command(c) == kHead +
          "cd -- ~/'dev server' 2>/dev/null || { printf 'wsmac: cannot cd to %s; using home\\n' "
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
