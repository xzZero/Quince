#include "wsm/webdav_server.hpp"

#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <linux/openat2.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <random>
#include <sstream>
#include <vector>

namespace wsm::runtime {
namespace fs = std::filesystem;

namespace {

// ---------------------------------------------------------------- text helpers

std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string url_decode(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && std::isxdigit(static_cast<unsigned char>(s[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(s[i + 2]))) {
            o.push_back(static_cast<char>(std::stoi(s.substr(i + 1, 2), nullptr, 16)));
            i += 2;
        } else {
            o.push_back(s[i]);
        }
    }
    return o;
}

// "/a/b%20c/" -> {"a", "b c"}, each segment decoded on its own. False, before any lookup, for a
// segment that decodes to "." or "..", holds NUL or a "/" (%2f), or is empty inside the path
// ("//"); only a trailing "/" may be empty.
bool split_path(const std::string& raw, std::vector<std::string>& segs) {
    segs.clear();
    if (raw.empty() || raw[0] != '/') return false;
    size_t at = 1;
    while (at <= raw.size()) {
        size_t end = raw.find('/', at);
        if (end == std::string::npos) end = raw.size();
        const std::string part = raw.substr(at, end - at);
        if (part.empty()) {
            if (end < raw.size()) return false;   // "//"
        } else {
            const std::string d = url_decode(part);
            if (d.empty() || d == "." || d == ".." || d.find('\0') != std::string::npos || d.find('/') != std::string::npos)
                return false;
            segs.push_back(d);
        }
        at = end + 1;
    }
    return true;
}

std::string url_encode_segment(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string o;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o.push_back(static_cast<char>(c));
        else { o.push_back('%'); o.push_back(hex[c >> 4]); o.push_back(hex[c & 15]); }
    }
    return o;
}

std::string xml_escape(const std::string& s) {
    std::string o;
    for (char c : s) {
        switch (c) {
            case '&': o += "&amp;"; break;
            case '<': o += "&lt;"; break;
            case '>': o += "&gt;"; break;
            case '"': o += "&quot;"; break;
            default: o.push_back(c);
        }
    }
    return o;
}

std::string http_date(std::time_t t) {
    std::tm g{};
    gmtime_r(&t, &g);
    char b[64];
    std::strftime(b, sizeof(b), "%a, %d %b %Y %H:%M:%S GMT", &g);
    return b;
}

std::string iso_date(std::time_t t) {
    std::tm g{};
    gmtime_r(&t, &g);
    char b[64];
    std::strftime(b, sizeof(b), "%Y-%m-%dT%H:%M:%SZ", &g);
    return b;
}

// macOS writes these next to every file on a network volume; they never reach Linux.
bool is_mac_litter(const std::string& name) {
    return name.rfind("._", 0) == 0 || name == ".DS_Store" || name == ".localized" || name == ".metadata_never_index" ||
           name == ".Spotlight-V100" || name == ".Trashes" || name == ".fseventsd" || name == ".hidden";
}

// The share token check: time depends only on the length, never on where a guess goes wrong.
bool same_token(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i) diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    return diff == 0;
}

// PUT writes "<name>.wsmac-put-<16 hex>.tmp" first (TD-22); a listing never shows one.
bool is_put_temp(const std::string& name) {
    return name.find(".wsmac-put-") != std::string::npos && name.size() > 4 && name.compare(name.size() - 4, 4, ".tmp") == 0;
}

// A desktop entry runs a command when a file manager or the session opens it: the guest never
// creates or changes one anywhere in a share (case ignored, to fail closed). L-109: trailing dots
// and spaces are ignored too, as vfat and exFAT drop them ("x.desktop." is stored as x.desktop).
bool is_desktop_entry(std::string name) {
    while (!name.empty() && (name.back() == '.' || name.back() == ' ')) name.pop_back();
    // L3: an NTFS stream name ("x.desktop::$DATA", "x.desktop:foo") lands in x.desktop.
    name = name.substr(0, name.find(':'));
    while (!name.empty() && (name.back() == '.' || name.back() == ' ')) name.pop_back();
    return name.size() >= 8 && lower(name.substr(name.size() - 8)) == ".desktop";
}

// ---------------------------------------------------------------- socket helpers

bool send_all(int s, const char* p, size_t n) {
    while (n) {
        const ssize_t k = send(s, p, std::min<size_t>(n, 1 << 20), MSG_NOSIGNAL);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return false;
        p += k; n -= static_cast<size_t>(k);
    }
    return true;
}
bool send_all(int s, const std::string& d) { return send_all(s, d.data(), d.size()); }

struct Conn {
    int s;
    std::string buf;   // bytes received but not consumed yet
    bool fill() {
        char tmp[65536];
        ssize_t k;
        do k = recv(s, tmp, sizeof(tmp), 0); while (k < 0 && errno == EINTR);
        if (k <= 0) return false;
        buf.append(tmp, static_cast<size_t>(k));
        return true;
    }
    bool read_line(std::string& line) {
        for (;;) {
            size_t nl = buf.find("\r\n");
            if (nl != std::string::npos) { line = buf.substr(0, nl); buf.erase(0, nl + 2); return true; }
            if (buf.size() > 65536 || !fill()) return false;
        }
    }
    // Calls sink(data, n) for exactly n bytes of body.
    template <class F> bool read_body(uint64_t n, F&& sink) {
        while (n) {
            if (buf.empty() && !fill()) return false;
            size_t k = static_cast<size_t>(std::min<uint64_t>(n, buf.size()));
            if (!sink(buf.data(), k)) return false;
            buf.erase(0, k);
            n -= k;
        }
        return true;
    }
    template <class F> bool read_chunked(F&& sink) {
        for (;;) {
            std::string line;
            if (!read_line(line)) return false;
            uint64_t n = std::strtoull(line.c_str(), nullptr, 16);
            if (n == 0) { std::string t; while (read_line(t) && !t.empty()) {} return true; }
            if (!read_body(n, sink)) return false;
            std::string crlf;
            if (!read_line(crlf)) return false;
        }
    }
};

struct Request {
    std::string method, path, version;
    std::map<std::string, std::string> h;   // lower-case names
    std::string header(const std::string& k) const { auto it = h.find(k); return it == h.end() ? std::string() : it->second; }
};

std::string response(int code, const char* reason, const std::string& body = {}, const std::string& type = {},
                     const std::string& extra = {}) {
    std::ostringstream o;
    o << "HTTP/1.1 " << code << " " << reason << "\r\n"
      << "Server: WSM\r\nDAV: 1,2\r\nMS-Author-Via: DAV\r\n"
      << "Content-Length: " << body.size() << "\r\n";
    if (!type.empty()) o << "Content-Type: " << type << "\r\n";
    o << extra << "\r\n" << body;
    return o.str();
}

std::string status_response(int code) {
    switch (code) {
        case 400: return response(400, "Bad Request");
        case 404: return response(404, "Not Found");
        case 405: return response(405, "Method Not Allowed");
        case 409: return response(409, "Conflict");
        case 412: return response(412, "Precondition Failed");
        default: return response(403, "Forbidden");
    }
}

// ---------------------------------------------------------------- path mapping

// "/<share>/<rest>" (decoded segments, after the token). No segments = the share list.
struct Target {
    bool root = false;            // the list of shares
    bool litter = false;          // a macOS AppleDouble/.DS_Store name: accepted, never stored
    Share share;
    std::vector<std::string> segs;   // segs[0] is the share's name as the client sent it
    bool writable() const { return !root && share.access == DriveAccess::ReadWrite; }
    std::string rel() const {   // below the share root; "." for the root itself
        std::string r;
        for (size_t i = 1; i < segs.size(); ++i) r += (i > 1 ? "/" : "") + segs[i];
        return r.empty() ? "." : r;
    }
};

// Only shares map, by name without case; an unknown or Off share is not found (TD-06).
bool map_path(const std::vector<std::string>& segs, const std::vector<Share>& shares, Target& t) {
    t.segs = segs;
    if (segs.empty()) { t.root = true; return true; }
    const auto share = std::find_if(shares.begin(), shares.end(), [&](const Share& d) { return lower(d.name) == lower(segs[0]); });
    if (share == shares.end() || share->access == DriveAccess::Off) return false;
    t.share = *share;
    t.litter = segs.size() > 1 && is_mac_litter(segs.back());
    return true;
}

// ---------------------------------------------------------------- I/O on verified fds
// Every lookup is an openat2 below the share's root fd that refuses "..", absolute paths and
// every symlink; every change is an *at call on a parent fd opened that way. The fd's own path
// (handle_final_path) is then checked again against the share and the protected paths.

struct Fd {
    int fd = -1;
    Fd() = default;
    explicit Fd(int v) : fd(v) {}
    Fd(Fd&& o) noexcept : fd(o.fd) { o.fd = -1; }
    Fd& operator=(Fd&& o) noexcept { if (this != &o) { reset(); fd = o.fd; o.fd = -1; } return *this; }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    ~Fd() { reset(); }
    void reset() { if (fd >= 0) ::close(fd); fd = -1; }
    bool ok() const { return fd >= 0; }
};

int open_beneath(int dirfd, const std::string& rel, uint64_t flags) {
    open_how how{};
    how.flags = flags | O_CLOEXEC;
    how.resolve = RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS | RESOLVE_NO_MAGICLINKS;
    long r;
    do r = syscall(SYS_openat2, dirfd, rel.c_str(), &how, sizeof(how)); while (r < 0 && errno == EINTR);
    return static_cast<int>(r);
}

// An open/lookup errno as an HTTP status: missing is 404, anything else (a symlink, "..",
// no permission) 403.
int status_of(int err) { return err == ENOENT || err == ENOTDIR ? 404 : 403; }

// A request's place: the share's root fd, and for anything below the root the verified parent
// fd and the leaf name. Resolved once; every later step works on these fds.
struct Place {
    Fd root, parent;
    std::string root_final, parent_final, name;   // name "" = the share root itself
    std::string final() const { return name.empty() ? root_final : parent_final + "/" + name; }
};

// 0, or the HTTP status to answer with.
int resolve(const Target& t, ShareUse use, const std::vector<fs::path>& guarded, Place& pl) {
    pl.root = Fd(::open(t.share.root.c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC));
    if (!pl.root.ok()) return 404;
    const auto rf = handle_final_path(pl.root.fd);
    // The root itself is checked again: a share folder replaced by a symlink to "/" or into a
    // protected folder since the policy was read is refused.
    if (!rf || *rf != t.share.root.string() || !valid_share_path(*rf) || path_is_protected(*rf, guarded)) return 403;
    pl.root_final = *rf;
    if (t.segs.size() < 2) return 0;
    const std::string rel = t.rel();
    // Protected before any lookup, so a missing protected folder answers 403, not 404/409.
    if (!share_final_allowed(pl.root_final + "/" + rel, pl.root_final, use, guarded)) return 403;
    const size_t slash = rel.rfind('/');
    pl.name = slash == std::string::npos ? rel : rel.substr(slash + 1);
    pl.parent = Fd(open_beneath(pl.root.fd, slash == std::string::npos ? "." : rel.substr(0, slash), O_PATH | O_DIRECTORY));
    if (!pl.parent.ok()) return status_of(errno);
    const auto pf = handle_final_path(pl.parent.fd);
    if (!pf) return 403;
    pl.parent_final = *pf;
    return share_final_allowed(pl.final(), pl.root_final, use, guarded) ? 0 : 403;
}

// The fd the place's dir entries are relative to, and the name within it.
int dir_of(const Place& pl) { return pl.name.empty() ? pl.root.fd : pl.parent.fd; }
std::string leaf_of(const Place& pl) { return pl.name.empty() ? "." : pl.name; }

// Opens the place's target (never through a symlink) and checks the fd's own path; 0 or a status.
int open_target(const Place& pl, uint64_t flags, ShareUse use, const std::vector<fs::path>& guarded, Fd& out) {
    out = Fd(open_beneath(dir_of(pl), leaf_of(pl), flags));
    if (!out.ok()) return status_of(errno);
    const auto f = handle_final_path(out.fd);
    return f && share_final_allowed(*f, pl.root_final, use, guarded) ? 0 : 403;
}

bool exists_at(int dir, const std::string& name, struct stat* st = nullptr) {
    struct stat tmp{};
    return fstatat(dir, name.c_str(), st ? st : &tmp, AT_SYMLINK_NOFOLLOW) == 0;
}

// Calls f(name) for every entry of the open directory dir (not "." or "..").
template <class F> bool for_each_entry(int dir, F&& f) {
    const int fd = openat(dir, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return false;
    DIR* d = fdopendir(fd);
    if (!d) { ::close(fd); return false; }
    std::vector<std::string> names;
    while (dirent* e = readdir(d)) {
        const std::string n = e->d_name;
        if (n != "." && n != "..") names.push_back(n);
    }
    closedir(d);
    for (const auto& n : names) if (!f(n)) return false;
    return true;
}

// Removes dir/name and, for a real directory, everything below it; never follows a symlink.
bool remove_tree(int dir, const std::string& name) {
    struct stat st{};
    if (!exists_at(dir, name, &st)) return errno == ENOENT;
    if (S_ISDIR(st.st_mode)) {
        Fd sub(openat(dir, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        if (!sub.ok() || !for_each_entry(sub.fd, [&](const std::string& n) { return remove_tree(sub.fd, n); })) return false;
        return unlinkat(dir, name.c_str(), AT_REMOVEDIR) == 0;
    }
    return unlinkat(dir, name.c_str(), 0) == 0;
}

bool copy_bytes(int from, int to) {
    std::vector<char> buf(1 << 20);
    for (;;) {
        const ssize_t got = read(from, buf.data(), buf.size());
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) return false;
        if (got == 0) return true;
        for (ssize_t off = 0; off < got;) {
            const ssize_t put = write(to, buf.data() + off, static_cast<size_t>(got - off));
            if (put < 0 && errno == EINTR) continue;
            if (put <= 0) return false;
            off += put;
        }
    }
}

// COPY of sdir/sname to ddir/dname (which must not exist): only real directories and regular
// files; a symlink, device or FIFO anywhere fails the copy (it is never followed), and so does a
// hard-linked file unless links_ok ([automount] allowHardLinks, L-106).
bool copy_at(int sdir, const std::string& sname, int ddir, const std::string& dname, bool links_ok) {
    struct stat st{};
    if (!exists_at(sdir, sname, &st)) return false;
    if (S_ISREG(st.st_mode) && is_desktop_entry(dname)) return false;   // a COPY never makes one either
    if (S_ISDIR(st.st_mode)) {
        Fd s(openat(sdir, sname.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        if (!s.ok() || mkdirat(ddir, dname.c_str(), 0755) != 0) return false;
        Fd d(openat(ddir, dname.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        return d.ok() && for_each_entry(s.fd, [&](const std::string& n) { return copy_at(s.fd, n, d.fd, n, links_ok); });
    }
    if (!S_ISREG(st.st_mode) || (st.st_nlink > 1 && !links_ok)) return false;   // L-106: a hard link may be a protected file
    Fd in(openat(sdir, sname.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (!in.ok() || !copy_source_ok(in.fd, st, links_ok)) return false;
    Fd out(openat(ddir, dname.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, st.st_mode & 0777));
    return out.ok() && copy_bytes(in.fd, out.fd);
}

std::string random_hex16() {
    static std::mutex mu;
    static std::mt19937_64 gen{(static_cast<uint64_t>(std::random_device{}()) << 32) ^ std::random_device{}()};
    std::lock_guard<std::mutex> lk(mu);
    char b[17];
    std::snprintf(b, sizeof b, "%016llx", static_cast<unsigned long long>(gen()));
    return b;
}

std::string mime_of(const std::string& name) {
    const size_t dot = name.rfind('.');
    const std::string e = dot == std::string::npos ? std::string() : lower(name.substr(dot));
    static const std::map<std::string, std::string> m = {
        {".txt", "text/plain"}, {".html", "text/html"}, {".htm", "text/html"}, {".css", "text/css"},
        {".js", "text/javascript"}, {".json", "application/json"}, {".png", "image/png"}, {".jpg", "image/jpeg"},
        {".jpeg", "image/jpeg"}, {".gif", "image/gif"}, {".pdf", "application/pdf"}, {".mp4", "video/mp4"},
        {".mov", "video/quicktime"}, {".mp3", "audio/mpeg"}, {".zip", "application/zip"}, {".svg", "image/svg+xml"}};
    auto it = m.find(e);
    return it == m.end() ? "application/octet-stream" : it->second;
}

void disk_space(int fd, uint64_t& free_bytes, uint64_t& used_bytes) {
    struct statvfs v{};
    if (fstatvfs(fd, &v) != 0) { free_bytes = used_bytes = 0; return; }
    free_bytes = static_cast<uint64_t>(v.f_bavail) * v.f_frsize;
    used_bytes = static_cast<uint64_t>(v.f_blocks - v.f_bfree) * v.f_frsize;
}

// One <D:response> of a PROPFIND.
std::string prop_entry(const std::string& href, const std::string& name, bool dir, uint64_t size, std::time_t mtime,
                       uint64_t quota_free = 0, uint64_t quota_used = 0, bool quota = false, const std::string& type = {}) {
    std::ostringstream o;
    o << "<D:response><D:href>" << xml_escape(href) << "</D:href><D:propstat><D:prop>"
      << "<D:displayname>" << xml_escape(name) << "</D:displayname>"
      << (dir ? "<D:resourcetype><D:collection/></D:resourcetype>" : "<D:resourcetype/>")
      << "<D:getlastmodified>" << http_date(mtime) << "</D:getlastmodified>"
      << "<D:creationdate>" << iso_date(mtime) << "</D:creationdate>";
    if (!dir) {
        o << "<D:getcontentlength>" << size << "</D:getcontentlength>"
          << "<D:getcontenttype>" << type << "</D:getcontenttype>"
          << "<D:getetag>\"" << std::hex << (static_cast<uint64_t>(mtime) ^ (size << 20)) << std::dec << "\"</D:getetag>";
    }
    if (quota) o << "<D:quota-available-bytes>" << quota_free << "</D:quota-available-bytes><D:quota-used-bytes>" << quota_used << "</D:quota-used-bytes>";
    o << "<D:supportedlock><D:lockentry><D:lockscope><D:exclusive/></D:lockscope><D:locktype><D:write/></D:locktype></D:lockentry></D:supportedlock>"
      << "<D:lockdiscovery/></D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>";
    return o.str();
}

// AppleDouble / Finder files, by lower-case share name and path below it (one server per process). Bounded:
// at most 64 MiB and 20000 files; the oldest are dropped first (macOS rewrites them as needed).
class LitterStore {
public:
    const std::string* find(const std::string& key) const {
        const auto it = files_.find(key);
        return it == files_.end() ? nullptr : &it->second.second;
    }
    void put(const std::string& key, std::string data) {
        erase(key);
        bytes_ += data.size();
        files_[key] = {++generation_, std::move(data)};
        order_.emplace_back(key, generation_);
        while ((bytes_ > kMaxBytes || files_.size() > kMaxFiles) && !order_.empty()) {
            const auto [old, gen] = order_.front();
            order_.pop_front();
            const auto it = files_.find(old);
            if (it != files_.end() && it->second.first == gen) erase(old);   // else replaced or gone since
        }
        if (order_.size() > 2 * files_.size() + 1024) {   // drop stale order entries
            std::deque<std::pair<std::string, uint64_t>> live;
            for (auto& e : order_) {
                const auto it = files_.find(e.first);
                if (it != files_.end() && it->second.first == e.second) live.push_back(std::move(e));
            }
            order_.swap(live);
        }
    }
    void erase(const std::string& key) {
        const auto it = files_.find(key);
        if (it == files_.end()) return;
        bytes_ -= it->second.second.size();
        files_.erase(it);
    }

private:
    static constexpr size_t kMaxBytes = 64u << 20, kMaxFiles = 20000;
    std::map<std::string, std::pair<uint64_t, std::string>> files_;   // key -> (generation, data)
    std::deque<std::pair<std::string, uint64_t>> order_;              // oldest first
    size_t bytes_ = 0;
    uint64_t generation_ = 0;
};
LitterStore& litter_store() { static LitterStore s; return s; }
std::mutex& litter_mu() { static std::mutex m; return m; }

bool dest_target(const Request& r, const std::string& token, const std::vector<Share>& shares, Target& t) {
    std::string d = r.header("destination");
    size_t scheme = d.find("://");
    if (scheme != std::string::npos) {
        size_t slash = d.find('/', scheme + 3);
        d = slash == std::string::npos ? "/" : d.substr(slash);
    }
    std::vector<std::string> segs;
    if (!split_path(d, segs) || segs.empty() || segs[0] != token) return false;
    return map_path(std::vector<std::string>(segs.begin() + 1, segs.end()), shares, t);
}

} // namespace

bool copy_source_ok(int fd, const struct stat& seen, bool links_ok) {
    struct stat st{};
    return ::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_dev == seen.st_dev && st.st_ino == seen.st_ino &&
           (st.st_nlink == 1 || links_ok);
}

WebDavServer::WebDavServer(uint16_t port, std::string token) : port_(port), token_(std::move(token)) {}
WebDavServer::~WebDavServer() { stop(); }

void WebDavServer::set_policy(std::function<std::vector<Share>()> provider) {
    std::lock_guard<std::mutex> lk(policy_mu_);
    policy_ = std::move(provider);
}

std::vector<Share> WebDavServer::shares() const {
    std::lock_guard<std::mutex> lk(policy_mu_);
    return policy_ ? policy_() : std::vector<Share>{};
}

void WebDavServer::set_protected_paths(std::vector<std::filesystem::path> paths) {
    std::lock_guard<std::mutex> lk(policy_mu_);
    protected_ = std::move(paths);
}

std::vector<std::filesystem::path> WebDavServer::protected_paths() const {
    std::lock_guard<std::mutex> lk(policy_mu_);
    return protected_;
}

bool WebDavServer::start(std::string& err) {
    if (running_.load()) return true;
    const int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) { err = std::string("socket: ") + std::strerror(errno); return false; }
    const int on = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port_);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);   // only this host (and the runtime through QEMU)
    socklen_t len = sizeof(a);
    const int wake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (wake < 0 || bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 || listen(s, 16) != 0 ||
        getsockname(s, reinterpret_cast<sockaddr*>(&a), &len) != 0) {
        err = "port " + std::to_string(port_) + " is in use (" + std::strerror(errno) + ")";
        ::close(s);
        if (wake >= 0) ::close(wake);
        return false;
    }
    port_ = ntohs(a.sin_port);
    listen_ = s;
    wake_ = wake;
    running_.store(true);
    acceptor_ = std::thread(&WebDavServer::accept_loop, this);
    return true;
}

void WebDavServer::stop() {
    if (!running_.exchange(false)) return;
    const uint64_t one = 1;
    (void)!write(wake_, &one, sizeof(one));
    if (acceptor_.joinable()) acceptor_.join();
    ::close(listen_);
    ::close(wake_);
    listen_ = wake_ = -1;
    // Wake every client thread blocked in recv/send and wait until all are gone: they use this.
    std::unique_lock<std::mutex> lk(clients_mu_);
    for (int c : clients_) shutdown(c, SHUT_RDWR);
    clients_cv_.wait(lk, [&] { return clients_.empty(); });
}

void WebDavServer::accept_loop() {
    while (running_.load()) {
        pollfd fds[2] = {{listen_, POLLIN, 0}, {wake_, POLLIN, 0}};
        if (poll(fds, 2, -1) < 0) { if (errno != EINTR) std::this_thread::sleep_for(std::chrono::milliseconds(50)); continue; }
        if (fds[1].revents) break;
        if (!(fds[0].revents & POLLIN)) continue;
        const int c = accept4(listen_, nullptr, nullptr, SOCK_CLOEXEC);
        if (c < 0) { if (errno != EINTR && errno != EAGAIN) std::this_thread::sleep_for(std::chrono::milliseconds(50)); continue; }
        {
            std::lock_guard<std::mutex> lk(clients_mu_);
            if (clients_.size() >= 32 || !running_.load()) { ::close(c); continue; }
            clients_.insert(c);
        }
        std::thread([this, c] {
            serve(c);
            std::lock_guard<std::mutex> lk(clients_mu_);
            clients_.erase(c);
            ::close(c);   // under the lock: stop() never shuts down a reused fd number
            clients_cv_.notify_all();
        }).detach();
    }
}

void WebDavServer::serve(int s) {
    timeval to{120, 0};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &to, sizeof(to));
    Conn c{s, {}};
    const std::string pre = "/" + token_;

    for (;;) {
        // ---- request line and headers
        Request r;
        std::string line;
        if (!c.read_line(line)) break;
        if (line.empty()) continue;
        {
            std::istringstream rl(line);
            rl >> r.method >> r.path >> r.version;
        }
        bool bad = false;
        while (c.read_line(line) && !line.empty()) {
            size_t colon = line.find(':');
            if (colon == std::string::npos) { bad = true; continue; }
            std::string v = line.substr(colon + 1);
            while (!v.empty() && v.front() == ' ') v.erase(0, 1);
            r.h[lower(line.substr(0, colon))] = v;
        }
        if (bad || r.method.empty()) break;
        const bool close_after = lower(r.header("connection")) == "close";
        const bool chunked = lower(r.header("transfer-encoding")).find("chunked") != std::string::npos;
        const uint64_t clen = std::strtoull(r.header("content-length").c_str(), nullptr, 10);

        // Reads (or skips) the body before answering, so the connection stays in step.
        std::string small_body;
        auto collect = [&](const char* p, size_t n) { if (small_body.size() < (1 << 20)) small_body.append(p, n); return true; };
        auto drain = [&] { return chunked ? c.read_chunked(collect) : c.read_body(clen, collect); };

        std::string path = r.path;
        size_t q = path.find('?');
        if (q != std::string::npos) path.erase(q);
        std::vector<std::string> segs;
        const bool well_formed = split_path(path, segs);
        Target t;
        const std::vector<Share> shared = shares();
        const bool ok_path = well_formed && !segs.empty() && same_token(segs[0], token_) &&
                             map_path(std::vector<std::string>(segs.begin() + 1, segs.end()), shared, t);
        std::string out;

        if (!enabled_.load() || !ok_path) {
            drain();
            out = !enabled_.load() ? response(403, "Forbidden") : !well_formed ? status_response(400) : response(404, "Not Found");
            send_all(s, out);
            break;
        }
        // href of the target, as the client should see it.
        std::string href = pre + "/";
        for (size_t i = 0; i < t.segs.size(); ++i) href += url_encode_segment(t.segs[i]) + (i + 1 < t.segs.size() ? "/" : "");

        // macOS's AppleDouble ("._name") and Finder files: kept in memory, never on the Linux
        // disk. macOS writes one next to a file before opening it and reads it back; when that
        // read failed it reported the file itself as "no permission".
        if (t.litter) {
            const std::string key = lower(t.share.name) + "/" + t.rel();
            auto& store = litter_store();
            std::unique_lock<std::mutex> lk(litter_mu());
            const std::string* it = store.find(key);
            if (r.method == "PUT") {
                std::string data;
                lk.unlock();
                auto keep = [&](const char* p, size_t n) { if (data.size() < (1u << 20)) data.append(p, n); return true; };
                if (!(chunked ? c.read_chunked(keep) : c.read_body(clen, keep))) break;
                lk.lock();
                const bool existed = store.find(key) != nullptr;
                store.put(key, std::move(data));
                out = existed ? response(204, "No Content") : response(201, "Created");
            } else {
                drain();
                if (r.method == "DELETE") { store.erase(key); out = response(204, "No Content"); }
                else if (r.method == "LOCK" || r.method == "UNLOCK" || r.method == "PROPPATCH" || r.method == "OPTIONS")
                    out = r.method == "UNLOCK" ? response(204, "No Content") : response(200, "OK", {}, {},
                          r.method == "LOCK" ? "Lock-Token: <opaquelocktoken:wsm-litter>\r\n" : "");
                else if (!it) out = response(404, "Not Found");
                else if (r.method == "PROPFIND")
                    out = response(207, "Multi-Status", "<?xml version=\"1.0\" encoding=\"utf-8\"?><D:multistatus xmlns:D=\"DAV:\">" +
                                   prop_entry(href, t.segs.back(), false, it->size(), std::time(nullptr), 0, 0, false,
                                              "application/octet-stream") + "</D:multistatus>", "application/xml; charset=utf-8");
                else if (r.method == "GET" || r.method == "HEAD")
                    out = response(200, "OK", r.method == "GET" ? *it : std::string(), "application/octet-stream");
                else if (r.method == "MOVE" || r.method == "COPY") {
                    Target d;
                    if (dest_target(r, token_, shared, d) && d.litter) {
                        std::string v = *it;
                        if (r.method == "MOVE") store.erase(key);
                        store.put(lower(d.share.name) + "/" + d.rel(), std::move(v));
                    }
                    out = response(201, "Created");
                } else out = response(405, "Method Not Allowed");
            }
            if (!send_all(s, out) || close_after) break;
            continue;
        }

        // H5: secrets, Quince's own files and the protected folders stay out of reach, and no
        // symlink leads out of the share, whatever the share's access. Canonical once per request.
        std::vector<fs::path> guarded;
        for (const auto& p : protected_paths())
            if (const auto f = share_final_path(p)) guarded.emplace_back(*f);
        const ShareUse use = r.method == "DELETE" || r.method == "MOVE" || r.method == "COPY" ? ShareUse::Tree : ShareUse::Entry;
        Place pl;
        const int placed = t.root || r.method == "OPTIONS" || r.method == "UNLOCK" ? 0 : resolve(t, use, guarded, pl);
        if (const auto hook = test_hook_; hook && placed == 0) hook(r.method);   // a copy: the hook may clear itself

        if (r.method == "OPTIONS") {
            drain();
            out = response(200, "OK", {}, {}, "Allow: OPTIONS, GET, HEAD, PUT, DELETE, MKCOL, COPY, MOVE, PROPFIND, PROPPATCH, LOCK, UNLOCK\r\n");
        } else if (r.method == "UNLOCK") {
            drain();
            out = response(204, "No Content");
        } else if (r.method == "PROPFIND") {
            drain();
            std::string body = "<?xml version=\"1.0\" encoding=\"utf-8\"?><D:multistatus xmlns:D=\"DAV:\">";
            const bool children = r.header("depth") != "0";
            Fd target;
            struct stat st{};
            int code = placed;
            if (t.root) {
                body += prop_entry(pre + "/", "Linux", true, 0, std::time(nullptr));
                if (children)
                    for (const auto& d : shared) {
                        if (d.access == DriveAccess::Off) continue;
                        uint64_t fr = 0, used = 0;
                        if (Fd rf(::open(d.root.c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC)); rf.ok()) disk_space(rf.fd, fr, used);
                        body += prop_entry(pre + "/" + url_encode_segment(d.name) + "/", d.name, true, 0, std::time(nullptr), fr, used, true);
                    }
            } else if (code == 0 && (code = open_target(pl, O_PATH, ShareUse::Entry, guarded, target)) == 0 && fstat(target.fd, &st) == 0) {
                const bool is_dir = S_ISDIR(st.st_mode);
                const std::string self_href = href + (is_dir ? "/" : "");
                const std::string name = t.segs.back();
                if (!is_dir && (!S_ISREG(st.st_mode) || (st.st_nlink > 1 && !allow_hard_links()))) code = 403;   // same as GET: no size/mtime of a hard link
                else {
                if (t.segs.size() == 1) {
                    uint64_t fr = 0, used = 0;
                    disk_space(target.fd, fr, used);
                    body += prop_entry(self_href, name, true, 0, st.st_mtime, fr, used, true);
                } else {
                    body += prop_entry(self_href, name, is_dir, static_cast<uint64_t>(st.st_size), st.st_mtime, 0, 0, false, mime_of(name));
                }
                if (is_dir && children) {
                    const std::string dir_final = pl.final();
                    for_each_entry(target.fd, [&](const std::string& n) {
                        struct stat cst{};
                        if (is_mac_litter(n) || is_put_temp(n) || fstatat(target.fd, n.c_str(), &cst, AT_SYMLINK_NOFOLLOW) != 0) return true;
                        // Symlinks, devices, FIFOs and hard-linked files are never served, so never listed; nor is a protected entry.
                        const bool d = S_ISDIR(cst.st_mode);
                        if ((!d && (!S_ISREG(cst.st_mode) || (cst.st_nlink > 1 && !allow_hard_links()))) || path_is_protected(fs::path(dir_final) / n, guarded)) return true;
                        body += prop_entry(href + "/" + url_encode_segment(n) + (d ? "/" : ""), n, d,
                                           d ? 0 : static_cast<uint64_t>(cst.st_size), cst.st_mtime, 0, 0, false, d ? std::string() : mime_of(n));
                        return true;
                    });
                }
                }
            } else if (code == 0) {
                code = 404;
            }
            body += "</D:multistatus>";
            out = code ? status_response(code) : response(207, "Multi-Status", body, "application/xml; charset=utf-8");
        } else if (r.method == "GET" || r.method == "HEAD") {
            drain();
            Fd file;
            struct stat st{};
            int code = placed;
            if (t.root) {
                code = 0;
                st.st_mode = S_IFDIR;
            } else if (code == 0 && (code = open_target(pl, O_PATH, ShareUse::Entry, guarded, file)) == 0) {
                // O_PATH and fstat first: only a regular file is opened for reading (a FIFO or
                // device never is), and the reopened fd must be the same file.
                struct stat again{};
                Fd data;
                if (fstat(file.fd, &st) != 0) code = 403;
                else if (S_ISREG(st.st_mode) && ((code = open_target(pl, O_RDONLY | O_NOCTTY | O_NONBLOCK, ShareUse::Entry, guarded, data)) != 0 ||
                                                 fstat(data.fd, &again) != 0 || again.st_dev != st.st_dev || again.st_ino != st.st_ino))
                    code = code ? code : 403;
                else if (S_ISREG(st.st_mode)) { file = std::move(data); st = again; }
            }
            if (code) {
                out = status_response(code);
            } else if (S_ISDIR(st.st_mode)) {
                out = response(200, "OK", "<html><body>Quince: Linux folders for macOS.</body></html>", "text/html");
            } else if (!S_ISREG(st.st_mode) || (st.st_nlink > 1 && !allow_hard_links())) {   // L-106: a hard link may be a protected file
                out = response(403, "Forbidden");
            } else {
                const uint64_t size = static_cast<uint64_t>(st.st_size);
                uint64_t from = 0, to_ = size ? size - 1 : 0;
                bool ranged = false;
                std::string range = r.header("range");
                if (range.rfind("bytes=", 0) == 0 && size) {
                    std::string spec = range.substr(6);
                    size_t dash = spec.find('-');
                    if (dash != std::string::npos) {
                        std::string a = spec.substr(0, dash), b = spec.substr(dash + 1);
                        if (a.empty()) { uint64_t n = std::strtoull(b.c_str(), nullptr, 10); from = n >= size ? 0 : size - n; }
                        else { from = std::strtoull(a.c_str(), nullptr, 10); if (!b.empty()) to_ = std::min<uint64_t>(std::strtoull(b.c_str(), nullptr, 10), size - 1); }
                        ranged = from <= to_ && from < size;
                        if (!ranged) { from = 0; to_ = size - 1; }
                    }
                }
                uint64_t len = size ? (to_ - from + 1) : 0;
                std::ostringstream hd;
                hd << "HTTP/1.1 " << (ranged ? "206 Partial Content" : "200 OK") << "\r\nServer: WSM\r\nAccept-Ranges: bytes\r\n"
                   << "Content-Type: " << mime_of(t.segs.back()) << "\r\nContent-Length: " << len << "\r\n"
                   << "Last-Modified: " << http_date(st.st_mtime) << "\r\n";
                if (ranged) hd << "Content-Range: bytes " << from << "-" << to_ << "/" << size << "\r\n";
                hd << "\r\n";
                if (!send_all(s, hd.str())) break;
                if (r.method == "GET" && len) {
                    std::vector<char> b(1 << 20);
                    uint64_t left = len, at = from;
                    bool okw = true;
                    while (left && okw) {
                        const ssize_t got = pread(file.fd, b.data(), static_cast<size_t>(std::min<uint64_t>(left, b.size())), static_cast<off_t>(at));
                        if (got < 0 && errno == EINTR) continue;
                        if (got <= 0) break;
                        okw = send_all(s, b.data(), static_cast<size_t>(got));
                        left -= static_cast<uint64_t>(got);
                        at += static_cast<uint64_t>(got);
                    }
                    if (!okw || left) break;   // the client can't trust this connection any more
                }
                if (close_after) break;
                continue;
            }
        } else if (r.method == "PUT") {
            struct stat old{};
            if (t.root || t.segs.size() < 2 || !t.writable() || is_desktop_entry(t.segs.back())) {
                drain(); out = response(403, "Forbidden");
            } else if (placed) {
                drain(); out = status_response(placed == 404 ? 409 : placed);
            } else if (const bool existed = exists_at(pl.parent.fd, pl.name, &old); existed && !S_ISREG(old.st_mode)) {
                drain(); out = response(S_ISDIR(old.st_mode) ? 405 : 403, S_ISDIR(old.st_mode) ? "Method Not Allowed" : "Forbidden");
            } else {
                // Into a temporary file in the verified parent fd, then renamed over the target: a
                // cancelled or failed upload leaves the old file as it was (TD-22).
                const std::string tmp = pl.name + ".wsmac-put-" + random_hex16() + ".tmp";
                Fd f(openat(pl.parent.fd, tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, existed ? (old.st_mode & 0777) : 0644));
                bool wrote = f.ok();
                auto write_body = [&](const char* p, size_t n) {
                    while (wrote && n) {
                        const ssize_t k = write(f.fd, p, n);
                        if (k < 0 && errno == EINTR) continue;
                        if (k <= 0) { wrote = false; break; }
                        p += k; n -= static_cast<size_t>(k);
                    }
                    return true;
                };
                const bool got = chunked ? c.read_chunked(write_body) : c.read_body(clen, write_body);
                const bool renamed = wrote && got && fsync(f.fd) == 0 && renameat(pl.parent.fd, tmp.c_str(), pl.parent.fd, pl.name.c_str()) == 0;
                if (f.ok() && !renamed) unlinkat(pl.parent.fd, tmp.c_str(), 0);
                if (!got) break;
                out = !renamed ? response(403, "Forbidden") : existed ? response(204, "No Content") : response(201, "Created");
            }
        } else if (r.method == "DELETE") {
            drain();
            Fd entry;
            int code = t.root || t.segs.size() < 2 || !t.writable() ? 403 : placed;
            if (code == 0) code = open_target(pl, O_PATH, ShareUse::Tree, guarded, entry);
            out = code ? status_response(code)
                       : remove_tree(pl.parent.fd, pl.name) ? response(204, "No Content") : response(403, "Forbidden");
        } else if (r.method == "MKCOL") {
            drain();
            int code = t.root || t.segs.size() < 2 || !t.writable() ? 403 : placed == 404 ? 409 : placed;
            if (code == 0 && mkdirat(pl.parent.fd, pl.name.c_str(), 0755) != 0) code = errno == EEXIST ? 405 : 403;
            out = code ? status_response(code) : response(201, "Created");
        } else if (r.method == "MOVE" || r.method == "COPY") {
            drain();
            Target d;
            Place dp;
            Fd from;
            const bool overwrite = lower(r.header("overwrite")) != "f";
            int code = 0;
            if (t.root || t.segs.size() < 2 || !dest_target(r, token_, shared, d) || d.root || d.segs.size() < 2) code = 403;
            else if (d.litter) code = 0;
            else if (!d.writable() || (r.method == "MOVE" && !t.writable()) || is_desktop_entry(d.segs.back())) code = 403;
            else if ((code = placed) == 0 && (code = open_target(pl, O_PATH, ShareUse::Tree, guarded, from)) == 0) {
                code = resolve(d, ShareUse::Tree, guarded, dp);
                if (code == 404) code = 409;
            }
            // A COPY into its own source would never end.
            if (code == 0 && r.method == "COPY" && path_is_protected(dp.final(), {pl.final()})) code = 403;
            struct stat dst{};
            const bool dest_existed = code == 0 && !d.litter && exists_at(dp.parent.fd, dp.name, &dst);
            if (dest_existed && !overwrite) code = 412;
            if (code == 0 && !d.litter) {
                bool ok;
                if (dest_existed && (r.method == "COPY" || S_ISDIR(dst.st_mode)) && !remove_tree(dp.parent.fd, dp.name)) ok = false;
                else if (r.method == "MOVE")
                    ok = renameat2(pl.parent.fd, pl.name.c_str(), dp.parent.fd, dp.name.c_str(), overwrite ? 0 : RENAME_NOREPLACE) == 0;
                else if (!(ok = copy_at(pl.parent.fd, pl.name, dp.parent.fd, dp.name, allow_hard_links())))
                    remove_tree(dp.parent.fd, dp.name);   // what was copied before the failure
                if (!ok) code = 409;
            }
            out = code ? status_response(code) : dest_existed ? response(204, "No Content") : response(201, "Created");
        } else if (r.method == "PROPPATCH") {
            drain();
            Fd target;
            int code = t.root ? 0 : !t.writable() ? 403 : placed;
            if (!t.root && code == 0) code = open_target(pl, O_PATH, ShareUse::Entry, guarded, target);
            const std::string body = "<?xml version=\"1.0\" encoding=\"utf-8\"?><D:multistatus xmlns:D=\"DAV:\"><D:response><D:href>" +
                                     xml_escape(href) + "</D:href><D:propstat><D:prop/><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response></D:multistatus>";
            out = code ? status_response(code) : response(207, "Multi-Status", body, "application/xml; charset=utf-8");
        } else if (r.method == "LOCK") {
            drain();
            // Locks are advisory only (one user, one Mac); macOS needs class 2 to mount read-write.
            int code = t.root ? 0 : placed == 404 ? 409 : placed;
            if (!t.root && code == 0) {
                Fd target;
                code = open_target(pl, O_PATH, ShareUse::Entry, guarded, target);
                if (code == 404 && t.segs.size() >= 2 && is_desktop_entry(pl.name)) code = 403;
                if (code == 404 && t.segs.size() >= 2) {
                    // LOCK on a new name creates it.
                    Fd made(t.writable() ? openat(pl.parent.fd, pl.name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644) : -1);
                    code = made.ok() ? 0 : 403;
                }
            }
            char tok[64];
            static std::atomic<uint64_t> lock_seq{0};
            std::snprintf(tok, sizeof(tok), "opaquelocktoken:wsm-%08lx-%08llx", static_cast<unsigned long>(std::time(nullptr)),
                          static_cast<unsigned long long>(++lock_seq));
            const std::string body = std::string("<?xml version=\"1.0\" encoding=\"utf-8\"?><D:prop xmlns:D=\"DAV:\"><D:lockdiscovery><D:activelock>") +
                                     "<D:locktype><D:write/></D:locktype><D:lockscope><D:exclusive/></D:lockscope><D:depth>0</D:depth>" +
                                     "<D:timeout>Second-3600</D:timeout><D:locktoken><D:href>" + tok + "</D:href></D:locktoken>" +
                                     "</D:activelock></D:lockdiscovery></D:prop>";
            out = code ? status_response(code)
                       : response(200, "OK", body, "application/xml; charset=utf-8", std::string("Lock-Token: <") + tok + ">\r\n");
        } else {
            drain();
            out = response(405, "Method Not Allowed");
        }
        if (const char* lg = std::getenv("WSMAC_SHARE_LOG")) {   // diagnostics: one line per request
            std::ofstream(lg, std::ios::app) << r.method << " " << path.substr(pre.size()) << " -> " << out.substr(9, 3)
                                             << " depth=" << r.header("depth") << "\n";
        }
        if (!send_all(s, out) || close_after) break;
    }
}

} // namespace wsm::runtime
