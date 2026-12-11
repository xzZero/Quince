#pragma once
// Secrets at rest (TD-01, spec 5.2): 0600 files owned by the current user in 0700 dirs. Every
// secret (runtime password, API token, interop token, ...) is written and read only here.
// Writes go through a unique temp file (fchmod 0600, fsync) and rename()/link() into place, so a
// reader never sees a partial file and a symlink planted at the path is replaced, never followed.
#include <fcntl.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace wsm::core {

enum class SecretPolicy {
    Tighten,     // group/other bits are removed and the secret is kept (loss is costly: password, key)
    Regenerate,  // a loose secret reads as nullopt; the caller writes a new one (tokens may have leaked)
};

namespace secret_detail {

struct Fd {
    int fd = -1;
    explicit Fd(int f) : fd(f) {}
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    ~Fd() { if (fd >= 0) ::close(fd); }
};

inline int open_retry(const char* path, int flags, mode_t mode = 0) {
    int fd;
    do fd = ::open(path, flags, mode); while (fd < 0 && errno == EINTR);
    return fd;
}

inline std::filesystem::path dir_of(const std::filesystem::path& file) {
    return file.has_parent_path() ? file.parent_path() : std::filesystem::path(".");
}

inline void fsync_dir(const std::filesystem::path& dir) {
    // Best effort: the file is already in place; a failure only weakens crash durability.
    Fd d(open_retry(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (d.fd >= 0) ::fsync(d.fd);
}

// <file>.tmp-<pid>-<tid>-<n>, 0600, holding the whole secret and fsynced. Empty path on failure.
inline std::filesystem::path write_temp(const std::filesystem::path& file, std::string_view secret) {
    static std::atomic<unsigned> counter{0};
    std::filesystem::path tmp = file;
    tmp += ".tmp-" + std::to_string(::getpid()) + "-" + std::to_string(::gettid()) + "-" + std::to_string(++counter);
    Fd f(open_retry(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (f.fd < 0) return {};
    bool ok = ::fchmod(f.fd, 0600) == 0;   // the umask may have stripped bits; never adds any
    for (size_t done = 0; ok && done < secret.size();) {
        const ssize_t n = ::write(f.fd, secret.data() + done, secret.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) ok = false; else done += static_cast<size_t>(n);
    }
    ok = ok && ::fsync(f.fd) == 0;
    const int fd = f.fd;
    f.fd = -1;
    ok = ::close(fd) == 0 && ok;
    if (!ok) {
        const int saved = errno;
        ::unlink(tmp.c_str());
        errno = saved;
        return {};
    }
    return tmp;
}

} // namespace secret_detail

// Creates only the missing levels of `dir`, each mkdir(0700)+fchmod 0700 (existing ancestors are
// never touched). Then `dir` itself must be a real directory (not a symlink) owned by the current
// user; group/other bits on it are removed. False (errno set) otherwise.
inline bool ensure_private_dir(const std::filesystem::path& dir) {
    std::vector<std::filesystem::path> missing;
    struct stat st{};
    for (auto cur = dir; !cur.empty() && ::lstat(cur.c_str(), &st) != 0; cur = cur.parent_path()) {
        if (errno != ENOENT) return false;
        missing.push_back(cur);
        if (cur == cur.parent_path()) break;
    }
    for (auto it = missing.rbegin(); it != missing.rend(); ++it) {
        if (::mkdir(it->c_str(), 0700) == 0) {
            // By fd, not by path: a symlink swapped in after mkdir is refused, never chmodded. (A
            // umask that takes the owner's read bit fails here: closed, not loose.)
            secret_detail::Fd made(secret_detail::open_retry(it->c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
            if (made.fd < 0 || ::fchmod(made.fd, 0700) != 0) return false;
        } else if (errno != EEXIST) {   // EEXIST: a concurrent creator won; checked below if it is `dir`
            return false;
        }
    }
    secret_detail::Fd d(secret_detail::open_retry(dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (d.fd < 0 || ::fstat(d.fd, &st) != 0) return false;
    if (st.st_uid != ::geteuid()) { errno = EPERM; return false; }
    if ((st.st_mode & 077) != 0 && ::fchmod(d.fd, 0700) != 0) return false;
    return true;
}

// Writes or replaces `file` atomically with mode 0600 whatever the umask.
inline bool write_secret_file(const std::filesystem::path& file, std::string_view secret) {
    const auto dir = secret_detail::dir_of(file);
    if (!ensure_private_dir(dir)) return false;
    const auto tmp = secret_detail::write_temp(file, secret);
    if (tmp.empty()) return false;
    // rename() replaces the directory entry: a symlink at `file` is replaced, never followed.
    if (::rename(tmp.c_str(), file.c_str()) != 0) {
        const int saved = errno;
        ::unlink(tmp.c_str());
        errno = saved;
        return false;
    }
    secret_detail::fsync_dir(dir);
    return true;
}

// Creates `file` only if nothing (not even a dangling symlink) is at that path. False with errno
// EEXIST when it exists. The content is always complete when the file becomes visible.
inline bool create_secret_file_exclusive(const std::filesystem::path& file, std::string_view secret) {
    const auto dir = secret_detail::dir_of(file);
    if (!ensure_private_dir(dir)) return false;
    const auto tmp = secret_detail::write_temp(file, secret);
    if (tmp.empty()) return false;
    const bool linked = ::link(tmp.c_str(), file.c_str()) == 0;
    const int saved = errno;
    ::unlink(tmp.c_str());
    errno = saved;
    if (!linked) return false;
    secret_detail::fsync_dir(dir);
    return true;
}

// The secret without trailing CR/LF. Nullopt if `file` is missing, a symlink, not a regular file,
// owned by another user, unreadable, or (SecretPolicy::Regenerate) readable by group or others.
inline std::optional<std::string> read_secret_file(const std::filesystem::path& file,
                                                   SecretPolicy policy = SecretPolicy::Tighten) {
    // O_NONBLOCK: a FIFO planted at the path must not block the open; fstat refuses it below.
    secret_detail::Fd f(secret_detail::open_retry(file.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NOCTTY | O_NONBLOCK));
    if (f.fd < 0) return std::nullopt;
    struct stat st{};
    if (::fstat(f.fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != ::geteuid()) return std::nullopt;
    if ((st.st_mode & 077) != 0) {
        if (policy == SecretPolicy::Regenerate) return std::nullopt;
        if (::fchmod(f.fd, 0600) != 0) return std::nullopt;
    }
    std::string content;
    char buf[4096];
    for (;;) {
        const ssize_t n = ::read(f.fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return std::nullopt;
        if (n == 0) break;
        content.append(buf, static_cast<size_t>(n));
    }
    while (!content.empty() && (content.back() == '\r' || content.back() == '\n')) content.pop_back();
    return content;
}

// `bytes` random bytes from getrandom(2) as 2*bytes lowercase hex chars in `out`.
inline bool random_hex(size_t bytes, std::string& out) {
    std::vector<unsigned char> raw(bytes);
    for (size_t got = 0; got < bytes;) {
        const ssize_t n = ::getrandom(raw.data() + got, bytes - got, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return false;
        got += static_cast<size_t>(n);
    }
    static constexpr char kHex[] = "0123456789abcdef";
    out.clear();
    out.reserve(bytes * 2);
    for (unsigned char b : raw) { out.push_back(kHex[b >> 4]); out.push_back(kHex[b & 15]); }
    ::explicit_bzero(raw.data(), raw.size());
    return true;
}

} // namespace wsm::core
