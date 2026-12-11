#include "wsmac/cli.hpp"

#include "wsm/product.hpp"
#include "wsm/secret_file.hpp"
#include "wsm/ssh_private_key.hpp"
#include "wsm/ssh_tools.hpp"
#include "wsm/vm_paths.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <climits>
#include <cstdlib>

namespace wsmac {
namespace {

namespace fs = std::filesystem;

constexpr const char* kStart = "# >>> quince >>>";
constexpr const char* kEnd = "# <<< quince <<<";

// ssh expands %-tokens in these values; %% is a literal %.
std::string ssh_escape(const std::string& s) {
    std::string out;
    for (char c : s) out += c == '%' ? std::string("%%") : std::string(1, c);
    return out;
}
bool ssh_quotable(const std::string& s) { return s.find_first_of("\"\n\r") == std::string::npos; }

// Offset of the first line, at or after from, that starts with marker; npos if none.
size_t find_line(const std::string& text, const std::string& marker, size_t from = 0) {
    for (size_t at = from; at < text.size();) {
        const size_t end = text.find('\n', at);
        if (text.compare(at, marker.size(), marker) == 0) return at;
        if (end == std::string::npos) break;
        at = end + 1;
    }
    return std::string::npos;
}

// Where the block goes: before the first Host, Match or Include line, so no "Host *" or included
// file can set our options first (ssh takes the first value it sees). End of file otherwise.
size_t block_position(const std::string& text) {
    for (size_t at = 0; at < text.size();) {
        size_t word = text.find_first_not_of(" \t", at);
        if (word != std::string::npos && word < text.size()) {
            size_t stop = text.find_first_of(" \t=\r\n", word);
            if (stop == std::string::npos) stop = text.size();
            std::string kw = text.substr(word, stop - word);
            for (auto& c : kw) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (kw == "host" || kw == "match" || kw == "include") return at;
        }
        const size_t end = text.find('\n', at);
        if (end == std::string::npos) break;
        at = end + 1;
    }
    return std::string::npos;
}

// The text without Quince's block (start marker line through end marker line); unchanged if absent.
// Markers count only at the start of a line.
std::string strip_block(const std::string& text) {
    const size_t start = find_line(text, kStart);
    if (start == std::string::npos) return text;
    size_t end = find_line(text, kEnd, start);
    if (end == std::string::npos) return text;
    end = text.find('\n', end);
    end = end == std::string::npos ? text.size() : end + 1;
    return text.substr(0, start) + text.substr(end);
}

// A file that may be absent, resolved through a symlink. The caller writes `path` (never the
// link), with the old mode and owner. nullopt: a dangling link, not a plain file, not ours, or
// unreadable; nothing is written then.
struct FileText {
    fs::path path;
    bool exists = false;
    std::string bytes;
    mode_t mode = 0600;
    uid_t uid = ::geteuid();
    gid_t gid = ::getegid();
};
std::optional<FileText> read_file(const fs::path& p, std::ostream& err) {
    FileText f;
    f.path = p;
    struct stat st{};
    if (::lstat(p.c_str(), &st) != 0) {
        if (errno == ENOENT) return f;
        err << "quince: cannot check " << p.string() << "\n";
        return std::nullopt;
    }
    if (S_ISLNK(st.st_mode)) {
        char real[PATH_MAX];
        if (!::realpath(p.c_str(), real)) {
            err << "quince: " << p.string() << " is a link to a missing file; add the quince entry by hand\n";
            return std::nullopt;
        }
        f.path = real;
    }
    const int fd = ::open(f.path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);
    if (fd < 0 || ::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != ::geteuid()) {
        if (fd >= 0) ::close(fd);
        err << "quince: " << p.string() << " is not a plain file you own; add the quince entry by hand\n";
        return std::nullopt;
    }
    char buf[65536];
    ssize_t n;
    while ((n = ::read(fd, buf, sizeof buf)) > 0 || (n < 0 && errno == EINTR))
        if (n > 0) f.bytes.append(buf, static_cast<size_t>(n));
    ::close(fd);
    if (n < 0) { err << "quince: cannot read " << p.string() << "; nothing was changed\n"; return std::nullopt; }
    f.exists = true;
    f.mode = st.st_mode & 07777;
    f.uid = st.st_uid;
    f.gid = st.st_gid;
    return f;
}

// Writes through a temp file in the same folder, given mode and owner first, then rename: a failure
// never leaves half a file, and a symlink at p is replaced, never followed.
bool replace_file(const fs::path& p, const std::string& s, mode_t mode, uid_t uid, gid_t gid, std::ostream& err) {
    std::string tmp = p.string() + ".quince-tmp-XXXXXX";
    const int fd = ::mkostemp(tmp.data(), O_CLOEXEC);
    if (fd < 0) { err << "quince: cannot write " << p.string() << "\n"; return false; }
    bool ok = ::fchmod(fd, mode) == 0 && ::fchown(fd, uid, gid) == 0;
    for (size_t done = 0; ok && done < s.size();) {
        const ssize_t n = ::write(fd, s.data() + done, s.size() - done);
        if (n < 0 && errno == EINTR) continue;
        ok = n > 0;
        if (ok) done += static_cast<size_t>(n);
    }
    ok = ::fsync(fd) == 0 && ok;
    ok = ::close(fd) == 0 && ok;
    if (!ok || ::rename(tmp.c_str(), p.c_str()) != 0) {
        ::unlink(tmp.c_str());
        err << "quince: cannot replace " << p.string() << "\n";
        return false;
    }
    return true;
}
bool write_private(const fs::path& p, const std::string& s, std::ostream& err) {
    return replace_file(p, s, 0600, ::geteuid(), ::getegid(), err);
}

fs::path backup_of(const fs::path& p) { return p.string() + ".quince-backup"; }   // the original bytes
fs::path absent_of(const fs::path& p) { return p.string() + ".quince-none"; }     // there was no file

bool write_all(int fd, const char* data, size_t len) {
    for (size_t done = 0; done < len;) {
        const ssize_t n = ::write(fd, data + done, len - done);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) { pollfd w{fd, POLLOUT, 0}; ::poll(&w, 1, -1); continue; }
        if (n <= 0) return false;
        done += static_cast<size_t>(n);
    }
    return true;
}

} // namespace

std::optional<std::string> ssh_config_quote(const std::string& path) {
    if (!ssh_quotable(path)) return std::nullopt;
    std::string out = "'";
    for (char c : path) out += c == '\'' ? std::string("'\\''") : c == '%' ? std::string("%%") : std::string(1, c);
    return out + "'";
}

std::string desktop_exec_quote(const std::string& path) {
    std::string out = "\"";
    for (char c : path) {
        if (c == '\\') out += "\\\\\\\\";   // the string escape (\\) first, then the quoting rule (\\): four
        else if (c == '"' || c == '`' || c == '$') out += std::string("\\") + c;
        else if (c == '%') out += "%%";
        else out += c;
    }
    return out + "\"";
}

std::optional<IntegratePaths> integrate_paths(const std::string& home, const std::string& xdg_config_home,
                                              const std::string& xdg_data_home, const std::string& root,
                                              const fs::path& exe, std::ostream& err) {
    if (home.empty() || !fs::path(home).is_absolute()) {
        err << "quince: HOME is not set to an absolute folder\n";
        return std::nullopt;
    }
    // The XDG spec: a relative value is invalid and ignored.
    const auto xdg = [&](const std::string& v, const fs::path& fallback) {
        return !v.empty() && fs::path(v).is_absolute() ? fs::path(v) : fs::path(home) / fallback;
    };
    IntegratePaths p;
    p.ssh_config = fs::path(home) / ".ssh" / "config";
    p.include_file = xdg(xdg_config_home, ".config") / "quince" / "ssh_config";
    p.desktop_file = xdg(xdg_data_home, fs::path(".local") / "share") / "applications" / "quince-shell.desktop";
    p.exe = exe;
    p.key = wsm::runtime::ssh_private_key_path(root);
    p.known_hosts = wsm::runtime::guest_known_hosts(root);
    // F-20: every other instance that has a guest key, by name.
    std::vector<std::string> names;
    std::error_code ec;
    for (fs::directory_iterator it(fs::path(root) / "runtime" / "config" / "instances", ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (it->is_directory(ec) && wsm::runtime::valid_instance_name(name) && name != wsm::product::kVmName) names.push_back(name);
    }
    std::sort(names.begin(), names.end());
    for (const auto& name : names) {
        const wsm::runtime::VmPaths vm{root, name};
        const std::string key = wsm::runtime::ssh_private_key_path(vm);
        if (!key.empty()) p.hosts.push_back({name, key, vm.guest_dir() / "known_hosts"});
    }
    return p;
}

bool integrate(const IntegratePaths& p, std::ostream& err) {
    if (p.exe.empty() || p.key.empty() || p.known_hosts.empty()) {
        err << "quince: the guest SSH key is missing. Finish Quince setup first.\n";
        return false;
    }
    // Everything is checked before anything is written.
    const auto proxy = ssh_config_quote(p.exe.string());
    bool quotable = proxy && ssh_quotable(p.include_file.string());
    for (const auto& h : p.hosts) quotable = quotable && ssh_quotable(h.key.string()) && ssh_quotable(h.known_hosts.string());
    if (!quotable || !ssh_quotable(p.key.string()) || !ssh_quotable(p.known_hosts.string())) {
        err << "quince: a path holds a newline or a '\"', which an ssh config cannot hold; nothing was changed\n";
        return false;
    }
    const auto current = read_file(p.ssh_config, err);
    if (!current) return false;

    // Quince's own ssh config. StrictHostKeyChecking yes: --ssh-proxy returns from wait_for_guest
    // only after quinced pinned the key (I12). The agent-off options are explicit because the
    // user's ssh does not get ssh_hardening_args' -F /dev/null.
    const auto host = [&](const std::string& alias, const std::string& instance, const fs::path& key, const fs::path& known_hosts) {
        return "Host " + alias + "\n    HostName " + alias + "\n    User wsm\n" +
               "    ProxyCommand " + *proxy + " --ssh-proxy" + (instance.empty() ? "" : " " + instance) + "\n" +
               "    IdentityFile \"" + ssh_escape(key.string()) + "\"\n    IdentitiesOnly yes\n    StrictHostKeyChecking yes\n" +
               "    UserKnownHostsFile \"" + ssh_escape(known_hosts.string()) + "\"\n" +
               "    HostKeyAlias " + wsm::product::kGuestHostKeyAlias + "\n    ForwardAgent no\n    ForwardX11 no\n";
    };
    std::string inc = host(wsm::product::kGuestHostKeyAlias, "", p.key, p.known_hosts);
    for (const auto& h : p.hosts) inc += host(std::string(wsm::product::kGuestHostKeyAlias) + "-" + h.instance, h.instance, h.key, h.known_hosts);
    if (!wsm::core::write_secret_file(p.include_file, inc)) {
        err << "quince: cannot write " << p.include_file.string() << "\n";
        return false;
    }

    // ~/.ssh/config: back up the original once, then exactly one block before the first host.
    const fs::path ssh_dir = p.ssh_config.parent_path();
    std::error_code ec;
    if (!current->exists && !fs::exists(fs::symlink_status(ssh_dir, ec)) && !wsm::core::ensure_private_dir(ssh_dir)) {
        err << "quince: cannot create " << ssh_dir.string() << "\n";
        return false;
    }
    const std::string& text = current->bytes;
    if (find_line(text, kStart) == std::string::npos && !fs::exists(backup_of(p.ssh_config), ec) &&
        !fs::exists(absent_of(p.ssh_config), ec)) {
        if (!write_private(current->exists ? backup_of(p.ssh_config) : absent_of(p.ssh_config), text, err)) return false;
    }
    const size_t first_nl = text.find('\n');
    const std::string eol = first_nl != std::string::npos && first_nl > 0 && text[first_nl - 1] == '\r' ? "\r\n" : "\n";
    const std::string block = std::string(kStart) + eol + "Include \"" + p.include_file.string() + "\"" + eol + kEnd + eol;
    std::string kept = strip_block(text);
    std::string next;
    if (const size_t at = block_position(kept); at != std::string::npos) {
        next = kept.substr(0, at) + block + kept.substr(at);
    } else {
        if (!kept.empty() && kept.back() != '\n') kept += eol;
        next = kept + block;
    }
    if (next != text && !replace_file(current->path, next, current->mode, current->uid, current->gid, err)) return false;

    // The shell launcher (WSMac's Windows Terminal profile on Linux).
    fs::create_directories(p.desktop_file.parent_path(), ec);
    const std::string desktop = "[Desktop Entry]\nType=Application\nName=Quince (macOS shell)\nExec=" + desktop_exec_quote(p.exe.string()) +
                                "\nTerminal=true\nIcon=utilities-terminal\nCategories=System;TerminalEmulator;\n";
    return replace_file(p.desktop_file, desktop, 0644, ::geteuid(), ::getegid(), err);
}

bool integrate_remove(const IntegratePaths& p, std::ostream& err) {
    std::error_code ec;
    const auto file = read_file(p.ssh_config, err);
    if (!file) return false;
    const auto backup_file = read_file(backup_of(p.ssh_config), err);
    if (!backup_file) return false;
    const std::string stripped = strip_block(file->bytes);
    const bool was_absent = fs::exists(absent_of(p.ssh_config), ec);
    const auto put = [&](const std::string& s) { return replace_file(file->path, s, file->mode, file->uid, file->gid, err); };
    bool ok = true;
    if (backup_file->exists) {
        // Unchanged since integrate (but for the line end added before the block): the original bytes.
        const std::string& backup = backup_file->bytes;
        const bool untouched = stripped == backup || stripped == backup + "\n" || stripped == backup + "\r\n";
        const std::string& want = untouched ? backup : stripped;
        if (file->exists && want != file->bytes) ok = put(want);
    } else if (was_absent) {
        if (stripped.empty()) fs::remove(file->path, ec);
        else ok = put(stripped);
    } else if (file->exists && stripped != file->bytes) {
        ok = put(stripped);
    }
    if (ok) {
        fs::remove(backup_of(p.ssh_config), ec);
        fs::remove(absent_of(p.ssh_config), ec);
    }
    fs::remove(p.include_file, ec);
    fs::remove(p.desktop_file, ec);
    return ok;
}

int relay_ssh(int in_fd, int out_fd, uint16_t port) {
    ::signal(SIGPIPE, SIG_IGN);   // ssh going away must end the relay, not kill it
    const int s = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (s < 0 || ::connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0) {
        if (s >= 0) ::close(s);
        return 255;
    }
    // Non-blocking sends: a blocking send while the guest waits for us to read would deadlock.
    ::fcntl(s, F_SETFL, ::fcntl(s, F_GETFL) | O_NONBLOCK);
    std::string up;            // read from in_fd, not yet sent
    size_t up_sent = 0;
    bool in_open = true;
    char buf[65536];
    for (;;) {
        const bool pending = up_sent < up.size();
        pollfd fds[2] = {{in_open && !pending ? in_fd : -1, POLLIN, 0}, {s, static_cast<short>(POLLIN | (pending ? POLLOUT : 0)), 0}};
        if (::poll(fds, 2, -1) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (fds[0].revents) {
            const ssize_t n = ::read(in_fd, buf, sizeof buf);
            if (n > 0) { up.assign(buf, static_cast<size_t>(n)); up_sent = 0; }
            else if (n == 0 || (errno != EINTR && errno != EAGAIN)) { in_open = false; ::shutdown(s, SHUT_WR); }   // keep reading (L-231)
        }
        if ((fds[1].revents & POLLOUT) && up_sent < up.size()) {
            const ssize_t n = ::send(s, up.data() + up_sent, up.size() - up_sent, MSG_NOSIGNAL);
            if (n > 0) up_sent += static_cast<size_t>(n);
            else if (n < 0 && errno != EINTR && errno != EAGAIN) break;
        }
        if (fds[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            const ssize_t n = ::recv(s, buf, sizeof buf, 0);
            if (n > 0) { if (!write_all(out_fd, buf, static_cast<size_t>(n))) break; }
            else if (n == 0 || (errno != EINTR && errno != EAGAIN)) break;   // the guest closed: done, even if ssh keeps stdin open
        }
    }
    ::close(s);
    return 0;
}

} // namespace wsmac
