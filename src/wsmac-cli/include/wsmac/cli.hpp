#pragma once
#include "wsm/guest_ssh.hpp"
#include "wsm/share_policy.hpp"
#include "wsm/wsmac_config.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <ostream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace wsmac {

enum class Verb { Help, Version, Status, Shutdown, Terminate, Run, Shell, SshProxy, Integrate, PathTool, List, SetDefault,
                   Unregister, Export, Import, ImportInPlace, Repair, Install, FileAccess,
                   MoveStorage, ResizeDisk, SetResources, Devtools, XcodeInstall, Quit,
                   KeychainImport, KeychainUnlock, Snapshot, Restore, SnapshotDelete, Clone };

struct Options {
    Verb verb = Verb::Shell;
    bool exec = false;                    // -e / --exec: no shell interpretation
    std::optional<std::string> cd;        // --cd <dir>; "~" = guest home
    std::optional<std::string> user;      // -u / --user, already checked against ^[a-z_][a-z0-9_-]{0,31}$
    std::vector<std::string> args;        // command words; for PathTool: {mode (-g|-l), path}
    bool remove = false;                  // --integrate --remove
    bool verbose = false;                 // -l -v: state and macOS columns (P3 L1)
    bool online = false;                  // -l -o / --list --online: macOS versions
    bool usb = false;                     // -l --usb: USB devices WSMac can give to macOS (H11-2)
    std::optional<std::string> instance;  // --set-default, --unregister, --export, --import*, --repair <name>; --install --name; --ssh-proxy [<name>]
    std::string macos = "tahoe";          // --install --version <slug> (P3 H2); --version alone is Verb::Version
    bool accept_license = false;          // --install / --devtools --accept-license
    bool devtools = false;                // --install ... --devtools: the developer tools after setup (P4 D2)
    bool allow_unsupported = false;       // --install --allow-unsupported: a known macOS not supported yet (V2 T2)
    bool file_access_on = true;           // --enable-file-access (true) / --disable-file-access (false)
    // Dynamic resources: --move-storage <folder> (args[0]) | --resume | --rollback | --delete-old,
    // --resize-disk <n>G|T, --set-resources [--memory <n>M|G] [--cpus <n>]; --restart for the last two.
    std::string storage_action;           // "move", "resume", "rollback" or "delete-old"
    uint64_t disk_bytes = 0;
    std::optional<uint64_t> memory_mib;
    std::optional<int> cpus;
    bool restart = false;
    std::string password;                 // --keychain-import: the identity file's password (main reads it, never argv)
};

struct ParseResult { Options opt; std::string error; };   // error non-empty = usage error, exit 2

ParseResult parse_args(const std::vector<std::string>& argv);   // argv[0] excluded

// The verbs whose quinced routes (instances, USB, storage and disk) come in P4: the option to
// name in "<verb> is available in a later Quince release (P4).", main exits 2. nullopt: available.
std::optional<std::string> later_release_verb(const Options&);

// The guest user for run/shell: -u if given, else user.default when it is not "wsm" (the ssh login user), else none.
std::optional<std::string> effective_user(const Options& o, const wsm::runtime::WsmacConfig& cfg);

// --integrate (F2): an Include line at the top of ~/.ssh/config pointing at Quince's own ssh
// config ("Host quince-guest"), and a .desktop shell launcher (Linux's take on WSMac's Windows
// Terminal profile). F-20: other instances (runtime/config/instances/*, P4) get
// "Host quince-guest-<name>" in the same Quince-owned file.
struct IntegrateHost {
    std::string instance;
    std::filesystem::path key;
    std::filesystem::path known_hosts;
};
struct IntegratePaths {
    std::filesystem::path ssh_config;    // $HOME/.ssh/config (written through its realpath if it is a symlink)
    std::filesystem::path include_file;  // $XDG_CONFIG_HOME/quince/ssh_config (Quince-owned, rewritten whole)
    std::filesystem::path desktop_file;  // $XDG_DATA_HOME/applications/quince-shell.desktop
    std::filesystem::path exe;           // /proc/self/exe
    std::filesystem::path key;           // ssh_private_key_path(root); empty: setup not finished
    std::filesystem::path known_hosts;   // I12: the pinned guest host key
    std::vector<IntegrateHost> hosts;    // F-20: the other instances that have a guest key
};
// Empty (or relative) XDG values fall back to $HOME/.config and $HOME/.local/share; an empty or
// relative home gives nullopt (and why, on err).
std::optional<IntegratePaths> integrate_paths(const std::string& home, const std::string& xdg_config_home,
                                              const std::string& xdg_data_home, const std::string& root,
                                              const std::filesystem::path& exe, std::ostream& err);
// Single-quoted for sh (' -> '\''), % -> %%; nullopt if it holds a newline, '"', '\' or '${'.
std::optional<std::string> ssh_config_quote(const std::string& path);
// "..." with " ` $ backslash-escaped, \ as \\\\ and % -> %% (Desktop Entry spec, Exec key).
std::string desktop_exec_quote(const std::string& path);
// Backs the config up once (or notes that there was none), then writes exactly one block, in the
// file's own line ends, at the very top. The block (managed by quince: rewritten or removed
// whole) is the lines from "# >>> quince >>>" through "# <<< quince <<<", each at the start of a
// line; a start line with no end line after it is left alone, with a warning on err. remove
// takes the block out and gives back the original bytes when the file was not edited since;
// otherwise it keeps the edits. Both are safe to repeat.
bool integrate(const IntegratePaths& p, std::ostream& err);
bool integrate_remove(const IntegratePaths& p, std::ostream& err);
// --ssh-proxy: copies in_fd -> 127.0.0.1:port and back to out_fd until the guest closes; EOF on
// in_fd half-closes. 0, or 255 when nothing answers on port (nothing is written to out_fd then).
int relay_ssh(int in_fd, int out_fd, uint16_t port);

// The guest working folder (C3): --cd ~ or ~/dir as is; an absolute --cd whose realpath lies in a
// share root's realpath is mapped, any other absolute --cd is a guest path as is; without --cd the
// realpath of host_cwd when it lies in a share. Otherwise "~", and one line on notice.
std::string resolve_guest_cwd(const Options& o, const std::string& host_cwd, const std::vector<wsm::runtime::Share>& shares,
                              std::ostream& notice);

// Runs a verb that needs no guest session and returns the exit code. Text written to out and
// err is UTF-8. token is the API bearer token ("" if unknown); port is quinced's API port.
// shares: what --path maps through.
int run_control(const Options&, const std::string& token, uint16_t port, std::ostream& out, std::ostream& err,
                const std::vector<wsm::runtime::Share>& shares = {});

// P2 X1 (--keychain-import): one line from fd without its "\n" and one trailing "\r". On a tty it
// prints prompt to stderr and reads with echo off; the terminal is restored after, also on SIGINT,
// SIGTERM, SIGHUP and SIGQUIT. At most 4096 bytes are read: nullopt when they hold no newline (a
// password too long is refused, never cut).
std::optional<std::string> read_secret_line(int fd, const std::string& prompt);

// --install (P3 H2): POST /api/setup/begin, then one line per change of /api/setup/progress every
// `poll` until setup ends. Exit codes: 0 ready, 1 setup failed, 2 usage, 3 --accept-license missing,
// 4 unknown or unsupported macOS version, 5 busy (another macOS runs or setup runs), 255 wsmacd
// unreachable, 130 after *cancelled turned true (Ctrl+C): setup is cancelled first.
int run_install(const Options&, const std::string& token, uint16_t port, std::ostream& out, std::ostream& err,
                const std::atomic<bool>* cancelled = nullptr, std::chrono::milliseconds poll = std::chrono::seconds(2));

// --devtools (P4 D2): waits for the guest (wait_for_guest, at most guest_wait_ms), keeps it awake,
// then runs the POST /api/devtools/install job and prints each new stage. 0 installed, 1 failed,
// 255 wsmacd or the guest unreachable.
int run_devtools(const std::string& token, uint16_t port, std::ostream& out, std::ostream& err,
                 uint32_t guest_wait_ms = 10 * 60 * 1000);
// L-405: longer than quinced's 3-hour devtools job limit, so quince prints the job's own error.
inline constexpr uint32_t kDevtoolsWaitMs = (3 * 60 + 15) * 60 * 1000;
// --xcode-install <Xcode.xip> --accept-license (P4 X1): POST /api/apps/install with the licence
// consent and the iOS platform, then GET /api/apps/install/status every `poll`, one line per new
// stage. 0 installed, 1 failed, 255 wsmacd unreachable.
int run_xcode_install(const Options&, const std::string& token, uint16_t port, std::ostream& out, std::ostream& err,
                      std::chrono::milliseconds poll = std::chrono::seconds(5));
inline constexpr const char* kXcodeLicenseText =
    "Installing Xcode accepts Apple's Xcode licence. Run again with --accept-license.";
// --quit (P5 Q1, L-12): POST /api/quit, then waits until daemon_running() is false (this install's
// wsmacd exited), checked every 500 ms for at most timeout. 0 exited, 1 no reply or still running.
int run_quit(const std::string& token, uint16_t port, std::ostream& out, std::ostream& err,
             const std::function<bool()>& daemon_running, std::chrono::milliseconds timeout = std::chrono::seconds(180));
// The text of the usage error for --devtools without --accept-license.
inline constexpr const char* kDevtoolsLicenseText =
    "Installing the developer tools accepts Apple's Command Line Tools licence. Run again with --accept-license.";

// --enable-file-access / --disable-file-access (C0, L-314): the runtime must already run. Opens
// System Settings > General > Sharing in macOS (POST /api/settings/file-access/open), prints the
// step the user takes there, then reads GET /api/settings/file-access every `poll`, at most
// `polls` times, until the state is as asked. WSMac never changes the switch itself. Exit codes:
// 0 the state is as asked, 1 it is not (or unknown) when the wait ends, 255 wsmacd unreachable.
int run_file_access(const Options&, const std::string& token, uint16_t port, std::ostream& out, std::ostream& err,
                    std::chrono::milliseconds poll = std::chrono::seconds(3), int polls = 60);

// One guest command run over SSH. Strings are UTF-8 and reach the guest shell only quoted.
struct RemoteSpec {
    std::string run_id;                        // 16 hex chars, see new_run_id()
    std::string guest_cwd;                     // already mapped, guest absolute or "~"; empty = home
    std::optional<std::string> user;
    std::vector<std::pair<std::string, std::string>> env;   // validated names [A-Za-z_][A-Za-z0-9_]*
    bool exec = false;
    std::vector<std::string> words;            // UTF-8; empty = interactive login shell
};

// 16 lowercase hex chars from getrandom(2); "" on failure (the CLI then exits 1).
std::string new_run_id();

// Throws std::invalid_argument on a bad run id, env name or NUL byte.
std::string build_remote_command(const RemoteSpec&);   // one string, passed as ssh's last argument
std::string pidfile_path(const std::string& run_id);   // "/tmp/wsmac-run-<id>.pid"
std::string stop_command(const std::string& run_id, int sig /*2 or 15*/);

// An absolute host path -> its guest path: realpath of the path and of the share roots first, so a link
// out of a share never maps. nullopt: not inside a share, or does not exist (realpath fails).
std::optional<std::string> map_host_path(const std::string& host, const std::vector<wsm::runtime::Share>& shares);

// QUINCEENV: "NAME[/flags]:..." lists the only host variables sent to the guest (none by default).
// /p maps one path, /l a ":" list element by element (both through the shares), /u is the default
// direction, /w (guest to host) sends nothing. Unset variables are skipped; bad names, flags or
// unmappable paths are skipped with a warning.
std::vector<std::pair<std::string, std::string>> quinceenv_vars(
    const std::string& spec, const std::function<std::optional<std::string>(const std::string&)>& lookup,
    const std::vector<wsm::runtime::Share>& shares, std::ostream& warn);

// After /api/vm/start: polls /api/vm/status until the guest's SSH is connected ("guest_connected"),
// at most timeout_ms. The start job ends when QEMU runs, minutes before macOS has booted (L-219).
// A "paused" state (QEMU crashed during boot, L-228) asks for /api/vm/start again.
// ssh_port (optional) gets the guest's SSH forward of that instance from the same status (L-302).
bool wait_for_guest(const std::string& token, uint16_t port, uint32_t timeout_ms, uint16_t* ssh_port = nullptr);

// --ssh-proxy [<name>] (L-317): with a name, only while wsmacd works on that instance (else the
// error names --set-default and nothing starts). Starts the runtime, waits for the guest and gives
// its SSH port; nullopt (and why, on err) otherwise.
std::optional<uint16_t> ssh_proxy_port(const std::optional<std::string>& instance, const std::string& token, uint16_t port,
                                       uint32_t timeout_ms, std::ostream& err);

// After a session ended with 255 or 127 although the guest still answers ssh (L-230): false when
// wsmacd says macOS is going away (state stopping, stopped, paused, starting or not installed, or
// the guest helper disconnected); true when it runs or wsmacd does not answer (trust the probe).
bool guest_still_running(const std::string& token, uint16_t port);

// One POST /api/vm/keepalive; true on a 200 reply.
bool heartbeat_once(const std::string& token, uint16_t port);

// Posts a keep-alive at once and then every 30 s until destroyed (wsmacd holds off the idle
// pause for 90 s after each). The destructor stops and joins the thread.
class Heartbeat {
public:
    Heartbeat(std::string token, uint16_t port);
    ~Heartbeat();
    Heartbeat(const Heartbeat&) = delete;
    Heartbeat& operator=(const Heartbeat&) = delete;

private:
    std::mutex mu_;
    std::condition_variable cv_;
    bool stop_ = false;
    std::thread thread_;
};

enum class Mode { Pty, Pipe };
Mode choose_mode(bool stdin_is_tty, bool stdout_is_tty);   // Pty only when isatty(0) && isatty(1)

// The fds the session ssh gets as its stdin, stdout and stderr (the caller keeps them).
struct StdFds { int in = 0, out = 1, err = 2; };

// ssh argv: path, "-tt" | "-T", guest_ssh_options(g, strict) (starts "-F", "/dev/null"), "--",
// "wsm@127.0.0.1", the remote command.
std::vector<std::string> session_argv(const wsm::runtime::GuestSsh&, Mode, const std::string& remote_command);

// Runs the remote command from the calling (main) thread and returns the exit code to use. Installs
// SIGINT, SIGTERM and SIGHUP handlers (even over an inherited SIG_IGN, L-227): SIGINT stops the
// guest command with kill -2, then -15, then SIGKILLs ssh; SIGTERM/SIGHUP send kill -15, give ssh
// 5 s, and return 128 + sig. Pty mode puts back the tty mode of fds.in after ssh ends. 255 with
// an unreachable guest prints why to std::cerr. guest_running (when set) is asked after a 255 or
// 127 that the ssh probe could not explain: false means macOS is going down (L-230), so the session
// was cut.
int run_session(const wsm::runtime::GuestSsh&, Mode, const std::string& remote_command, const std::string& run_id,
                StdFds fds = {}, const std::function<bool()>& guest_running = {});

} // namespace wsmac
