#include "wsmac/cli.hpp"

#include "wsm/guest_app_path.hpp"
#include "wsm/secret_file.hpp"

#include <stdexcept>
#include <string_view>

namespace wsmac {
namespace {

using wsm::runtime::guest_shell_quote;

// The run id is the only value placed unquoted (in the pid file path), so it is restricted to hex.
void check_run_id(const std::string& id) {
    if (id.empty() || id.size() > 16) throw std::invalid_argument("run id must be 1 to 16 hex chars");
    for (char c : id)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) throw std::invalid_argument("run id must be lowercase hex");
}

bool is_env_name(const std::string& name) {
    if (name.empty() || (name[0] >= '0' && name[0] <= '9')) return false;
    for (char c : name)
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
    return true;
}

// A NUL cannot travel in an ssh argument and would truncate the command.
void check_no_nul(const std::string& text) {
    if (text.find('\0') != std::string::npos) throw std::invalid_argument("NUL byte in guest command");
}

} // namespace

std::string new_run_id() {
    std::string id;
    return wsm::core::random_hex(8, id) ? id : std::string();
}

std::string pidfile_path(const std::string& run_id) {
    check_run_id(run_id);
    return "/tmp/wsmac-run-" + run_id + ".pid";
}

std::string build_remote_command(const RemoteSpec& spec) {
    const std::string pidfile = pidfile_path(spec.run_id);
    check_no_nul(spec.guest_cwd);
    if (spec.user) check_no_nul(*spec.user);
    for (const auto& word : spec.words) check_no_nul(word);

    // trap 'true', not trap '': an ignored signal stays ignored across exec, a handler does not,
    // so the child dies with 130 while this wrapper survives to report it (ssh would say 255).
    // HUP keeps its default (L-221): when the PTY closes (quince or its terminal was killed) this
    // wrapper, the session's controlling process, dies and the kernel hangs up the command too.
    // A trap would wait for the command to end first. The pid file then stays in /tmp.
    // Pipe mode has no tty, so nothing hangs up (L-222): a watchdog polls the sshd parent and,
    // once it is gone (quince and ssh killed), hangs up this wrapper's process group.
    // Its stdio is /dev/null so it never holds the ssh channel open.
    std::string cmd = "trap 'true' INT TERM; printf %s $$ > " + pidfile +
                      "; wsmac_pp=$PPID; ( while kill -0 $wsmac_pp 2>/dev/null; do sleep 1; done; kill -HUP -- -$$ ) "
                      "</dev/null >/dev/null 2>&1 & wsmac_wd=$!; export LANG=en_US.UTF-8; ";
    std::string env_args = " 'LANG=en_US.UTF-8'";   // the same variables again, for sudo (L1)
    for (const auto& [name, value] : spec.env) {
        if (!is_env_name(name)) throw std::invalid_argument("invalid environment variable name: " + name);
        check_no_nul(value);
        cmd += "export " + name + "=" + guest_shell_quote(value) + "; ";
        env_args += " " + guest_shell_quote(name + "=" + value);
    }
    if (!spec.guest_cwd.empty() && spec.guest_cwd != "~") {
        const auto cwd = guest_shell_quote(spec.guest_cwd);
        // "~/dir": ~ stays unquoted so the shell expands it (L-223).
        const bool home = spec.guest_cwd.compare(0, 2, "~/") == 0;
        const std::string cd = "cd -- " + (home ? "~/" + guest_shell_quote(spec.guest_cwd.substr(2)) : cwd) + " 2>/dev/null";
        // L-225: the /Volumes/<share> link comes minutes after the guest connects (mount and C2
        // run after the first-connect cleanup). Wait for the link, not for the folder, so a
        // missing folder in a present share fails at once; sleep fails on Ctrl+C and ends the wait.
        std::string wait;
        constexpr std::string_view kVolumes = "/Volumes/";
        if (spec.guest_cwd.compare(0, kVolumes.size(), kVolumes) == 0) {
            const std::string name = spec.guest_cwd.substr(kVolumes.size(), spec.guest_cwd.find('/', kVolumes.size()) - kVolumes.size());
            if (!name.empty()) {
                const auto root = guest_shell_quote(std::string(kVolumes) + name);
                wait = " || { wsmac_n=0; while [ ! -e " + root + " ] && [ $wsmac_n -lt 180 ]; do [ $wsmac_n -eq 0 ] && "
                       "printf 'quince: waiting for the shared folder %s\\n' " + root + " >&2; sleep 1 || break; "
                       "wsmac_n=$((wsmac_n+1)); done; " + cd + "; }";
            }
        }
        cmd += cd + wait + " || { printf 'quince: cannot cd to %s; using home\\n' " + cwd + " >&2; cd; }; ";
    }
    // sudo resets the environment, so the target user's shell gets LANG and QUINCEENV's variables through env.
    // No -n: with [user] passwordlessSudo off, sudo asks for the Mac password on a terminal (it fails at once without one).
    if (spec.user) cmd += "sudo -H -u " + guest_shell_quote(*spec.user) + " /usr/bin/env" + env_args + " ";
    cmd += "/bin/zsh -l";
    if (!spec.words.empty()) {
        if (spec.exec) {
            cmd += " -c 'exec -- \"$0\" \"$@\"'";   // "--": a first word such as -x is not an exec option (L7)
            for (const auto& word : spec.words) cmd += " " + guest_shell_quote(word);
        } else {
            // ssh/wsl semantics: argv joined with single spaces, interpreted by the guest shell.
            // POSIX argv does not show which words the user quoted, so the host shell already decided.
            std::string joined;
            for (size_t i = 0; i < spec.words.size(); ++i) joined += (i ? " " : "") + spec.words[i];
            cmd += " -c " + guest_shell_quote(joined);
        }
    }
    return cmd + "; rc=$?; kill $wsmac_wd 2>/dev/null; rm -f " + pidfile + "; exit $rc";
}

std::string stop_command(const std::string& run_id, int sig) {
    if (sig != 2 && sig != 15) throw std::invalid_argument("stop signal must be 2 or 15");
    // Signal the whole process group: sshd made the wrapper the group leader, so pgid = wrapper pid.
    return "p=$(cat " + pidfile_path(run_id) + " 2>/dev/null) && kill -" + std::to_string(sig) + " -- -$p 2>/dev/null; true";
}

} // namespace wsmac
