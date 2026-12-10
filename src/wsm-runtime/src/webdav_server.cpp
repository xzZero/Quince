#include "wsm/webdav_server.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cwctype>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <deque>
#include <map>
#include <mutex>
#include <random>
#include <sstream>
#include <vector>

namespace wsm::runtime {
namespace fs = std::filesystem;

namespace {

// ---------------------------------------------------------------- text helpers

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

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
    gmtime_s(&g, &t);
    char b[64];
    std::strftime(b, sizeof(b), "%a, %d %b %Y %H:%M:%S GMT", &g);
    return b;
}

std::string iso_date(std::time_t t) {
    std::tm g{};
    gmtime_s(&g, &t);
    char b[64];
    std::strftime(b, sizeof(b), "%Y-%m-%dT%H:%M:%SZ", &g);
    return b;
}

std::time_t to_time_t(fs::file_time_type ft) {
    using namespace std::chrono;
    auto sys = time_point_cast<system_clock::duration>(ft - fs::file_time_type::clock::now() + system_clock::now());
    return system_clock::to_time_t(sys);
}

// macOS writes these next to every file on a network volume; they never reach Windows.
bool is_mac_litter(const std::string& name) {
    return name.rfind("._", 0) == 0 || name == ".DS_Store" || name == ".localized" || name == ".metadata_never_index" ||
           name == ".Spotlight-V100" || name == ".Trashes" || name == ".fseventsd" || name == ".hidden";
}

// Windows files nobody can open, or that only confuse a Mac app.
bool is_windows_system(const std::wstring& name) {
    static const wchar_t* skip[] = {L"$recycle.bin", L"system volume information", L"pagefile.sys", L"hiberfil.sys",
                                    L"swapfile.sys", L"dumpstack.log.tmp", L"dumpstack.log", L"$winreagent", L"config.msi",
                                    L"recovery", L"$windows.~ws", L"$windows.~bt", L"$sysreset"};
    std::wstring l = name;
    for (auto& c : l) c = static_cast<wchar_t>(std::towlower(c));
    for (auto* s : skip) if (l == s) return true;
    return false;
}

// ---------------------------------------------------------------- socket helpers

bool send_all(SOCKET s, const char* p, size_t n) {
    while (n) {
        int k = send(s, p, static_cast<int>(std::min<size_t>(n, 1 << 20)), 0);
        if (k <= 0) return false;
        p += k; n -= static_cast<size_t>(k);
    }
    return true;
}
bool send_all(SOCKET s, const std::string& d) { return send_all(s, d.data(), d.size()); }

struct Conn {
    SOCKET s;
    std::string buf;   // bytes received but not consumed yet
    bool fill() {
        char tmp[65536];
        int k = recv(s, tmp, sizeof(tmp), 0);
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

// ---------------------------------------------------------------- path mapping

// "/C/Users/x" (decoded, after the token) -> C:\Users\x. Empty path = the drive list.
struct Target {
    bool root = false;            // the list of drives
    bool litter = false;          // a macOS AppleDouble/.DS_Store name: accepted, never stored
    fs::path path;                // otherwise the Windows path
    fs::path share_root;          // the share's root, which path must stay under
    std::vector<std::string> segs;
    DriveAccess access = DriveAccess::Off;   // of the share the path is in
    bool writable() const { return !root && access == DriveAccess::ReadWrite; }
};

// Only shares map, by name without case; an unknown or Off share is not found (TD-06).
bool map_path(const std::string& rel, const std::vector<Share>& shares, Target& t) {
    std::vector<std::string> segs;
    std::string cur;
    for (char c : rel + "/") {
        if (c == '/') { if (!cur.empty()) segs.push_back(cur); cur.clear(); }
        else cur.push_back(c);
    }
    for (auto& s : segs) {
        if (s == "." || s == ".." || !safe_path_segment(s)) return false;
        for (unsigned char c : s) if (c < 0x20 || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') return false;
    }
    t.segs = segs;
    if (segs.empty()) { t.root = true; return true; }
    const std::wstring wanted = widen(segs[0]);
    const auto drive = std::find_if(shares.begin(), shares.end(), [&](const Share& d) {
        const std::wstring name = widen(d.name);
        return CompareStringOrdinal(name.data(), static_cast<int>(name.size()), wanted.data(), static_cast<int>(wanted.size()), TRUE) == CSTR_EQUAL;
    });
    if (drive == shares.end() || drive->access == DriveAccess::Off) return false;
    t.access = drive->access;
    t.share_root = drive->root;
    fs::path p = drive->root;
    for (size_t i = 1; i < segs.size(); ++i) p /= widen(segs[i]);
    t.path = p;
    t.litter = segs.size() > 1 && is_mac_litter(segs.back());
    return true;
}

// PUT writes "<name>.wsmac-put-<16 hex>.tmp" first (TD-22); a listing never shows one.
bool is_put_temp(const std::string& name) {
    return name.find(".wsmac-put-") != std::string::npos && name.size() > 4 && name.compare(name.size() - 4, 4, ".tmp") == 0;
}

// ---------------------------------------------------------------- I/O on verified handles
// A path is checked first (share_path_allowed), but the guest can swap a folder for a junction
// before the file is opened. So every read and write goes through a handle whose own final
// path is checked again (share_final_allowed) before it is used (review item 1).

struct Handle {
    HANDLE h = INVALID_HANDLE_VALUE;
    Handle() = default;
    explicit Handle(HANDLE v) : h(v) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    bool ok() const { return h != INVALID_HANDLE_VALUE; }
};

constexpr DWORD kShareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

// The object itself (a junction or symlink is opened as the link, not followed).
HANDLE open_entry(const fs::path& p, DWORD access) {
    return CreateFileW(p.c_str(), access, kShareAll, nullptr, OPEN_EXISTING,
                       FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
}

bool is_reparse(HANDLE h) {
    FILE_BASIC_INFO info{};
    return !GetFileInformationByHandleEx(h, FileBasicInfo, &info, sizeof(info)) ||
           (info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

bool handle_allowed(HANDLE h, const fs::path& share_root, ShareUse use, const std::vector<fs::path>& guarded) {
    const auto f = handle_final_path(h);
    return f && share_final_allowed(*f, share_root, use, guarded);
}

// The final path a new entry `leaf` would get next to the open `sibling` (same folder).
std::optional<std::wstring> sibling_final(HANDLE sibling, const std::wstring& leaf) {
    const auto f = handle_final_path(sibling);
    if (!f) return std::nullopt;
    return fs::path(*f).parent_path().wstring() + L"\\" + leaf;
}

bool delete_by_handle(HANDLE h) {
    FILE_DISPOSITION_INFO d{TRUE};
    return SetFileInformationByHandle(h, FileDispositionInfo, &d, sizeof(d)) != 0;
}

// Renames the open entry h to `leaf` inside the open folder `dir`, relative to that folder's
// handle, so no path is resolved again. SetFileInformationByHandle rejects a RootDirectory
// (ERROR_INVALID_PARAMETER), so this calls NtSetInformationFile, which takes one.
bool rename_by_handle(HANDLE h, HANDLE dir, const std::wstring& leaf, bool replace) {
    struct IoStatus { void* status_or_pointer; ULONG_PTR information; };
    using SetInformationFile = LONG(NTAPI*)(HANDLE, IoStatus*, void*, ULONG, int);
    static const auto set_information = reinterpret_cast<SetInformationFile>(
        GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtSetInformationFile"));
    constexpr int kFileRenameInformation = 10;
    if (!set_information || !dir) return false;
    std::vector<unsigned char> buf(sizeof(FILE_RENAME_INFO) + leaf.size() * sizeof(wchar_t));
    auto* info = reinterpret_cast<FILE_RENAME_INFO*>(buf.data());   // same layout as FILE_RENAME_INFORMATION
    info->ReplaceIfExists = replace ? TRUE : FALSE;
    info->RootDirectory = dir;
    info->FileNameLength = static_cast<DWORD>(leaf.size() * sizeof(wchar_t));
    std::memcpy(info->FileName, leaf.data(), leaf.size() * sizeof(wchar_t));
    IoStatus io{};
    return set_information(h, &io, info, static_cast<ULONG>(buf.size()), kFileRenameInformation) >= 0;   // NT_SUCCESS
}

bool copy_bytes(HANDLE from, HANDLE to) {
    std::vector<char> buf(1 << 20);
    for (DWORD got = 0;;) {
        if (!ReadFile(from, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr)) return false;
        if (got == 0) return true;
        DWORD put = 0;
        if (!WriteFile(to, buf.data(), got, &put, nullptr) || put != got) return false;
    }
}

// COPY without following links: every source entry is opened as itself and refused if it is
// a reparse point; every source and destination handle is checked before it is used.
bool copy_verified(const fs::path& src, const fs::path& dst, const fs::path& src_root, const fs::path& dst_root,
                   const std::vector<fs::path>& guarded) {
    Handle in(open_entry(src, GENERIC_READ));
    if (!in.ok() || is_reparse(in.h) || !handle_allowed(in.h, src_root, ShareUse::Entry, guarded)) return false;
    FILE_BASIC_INFO info{};
    if (!GetFileInformationByHandleEx(in.h, FileBasicInfo, &info, sizeof(info))) return false;
    if (info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        if (!CreateDirectoryW(dst.c_str(), nullptr)) return false;
        Handle out(open_entry(dst, DELETE | FILE_READ_ATTRIBUTES));
        if (!out.ok()) return false;
        if (is_reparse(out.h) || !handle_allowed(out.h, dst_root, ShareUse::Entry, guarded)) { delete_by_handle(out.h); return false; }
        WIN32_FIND_DATAW fd{};
        HANDLE find = FindFirstFileW((src / L"*").c_str(), &fd);
        if (find == INVALID_HANDLE_VALUE) return true;
        bool ok = true;
        do {
            const std::wstring n = fd.cFileName;
            if (n == L"." || n == L"..") continue;
            ok = copy_verified(src / n, dst / n, src_root, dst_root, guarded);
        } while (ok && FindNextFileW(find, &fd));
        FindClose(find);
        return ok;
    }
    Handle out(CreateFileW(dst.c_str(), GENERIC_WRITE | DELETE | FILE_READ_ATTRIBUTES, 0, nullptr, CREATE_NEW,
                           FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!out.ok()) return false;
    if (!handle_allowed(out.h, dst_root, ShareUse::Entry, guarded) || !copy_bytes(in.h, out.h)) {
        delete_by_handle(out.h);
        return false;
    }
    return true;
}

std::wstring random_hex16() {
    static std::mutex mu;
    static std::mt19937_64 gen{(static_cast<uint64_t>(std::random_device{}()) << 32) ^ std::random_device{}()};
    std::lock_guard<std::mutex> lk(mu);
    wchar_t b[17];
    swprintf(b, 17, L"%016llx", static_cast<unsigned long long>(gen()));
    return b;
}

std::string mime_of(const fs::path& p) {
    std::string e = lower(narrow(p.extension().wstring()));
    static const std::map<std::string, std::string> m = {
        {".txt", "text/plain"}, {".html", "text/html"}, {".htm", "text/html"}, {".css", "text/css"},
        {".js", "text/javascript"}, {".json", "application/json"}, {".png", "image/png"}, {".jpg", "image/jpeg"},
        {".jpeg", "image/jpeg"}, {".gif", "image/gif"}, {".pdf", "application/pdf"}, {".mp4", "video/mp4"},
        {".mov", "video/quicktime"}, {".mp3", "audio/mpeg"}, {".zip", "application/zip"}, {".svg", "image/svg+xml"}};
    auto it = m.find(e);
    return it == m.end() ? "application/octet-stream" : it->second;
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

// AppleDouble / Finder files, by lower-case Windows path (one server per process). Bounded:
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

bool dest_target(const Request& r, const std::string& token, const std::vector<Share>& drives, Target& t) {
    std::string d = r.header("destination");
    size_t scheme = d.find("://");
    if (scheme != std::string::npos) {
        size_t slash = d.find('/', scheme + 3);
        d = slash == std::string::npos ? "/" : d.substr(slash);
    }
    d = url_decode(d);
    const std::string pre = "/" + token;
    if (d.rfind(pre, 0) != 0) return false;
    return map_path(d.substr(pre.size()), drives, t);
}

} // namespace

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
    WSADATA w{};
    WSAStartup(MAKEWORD(2, 2), &w);
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) { err = "socket"; return false; }
    BOOL excl = TRUE;
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&excl), sizeof(excl));
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port_);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);   // only this PC (and the runtime through QEMU)
    if (bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 || listen(s, 16) != 0) {
        err = "port " + std::to_string(port_) + " is in use";
        closesocket(s);
        return false;
    }
    sockaddr_in bound{};
    int bound_len = sizeof(bound);
    if (getsockname(s, reinterpret_cast<sockaddr*>(&bound), &bound_len) == 0) port_ = ntohs(bound.sin_port);
    listen_ = static_cast<uintptr_t>(s);
    running_.store(true);
    acceptor_ = std::thread(&WebDavServer::accept_loop, this);
    return true;
}

void WebDavServer::stop() {
    if (!running_.exchange(false)) return;
    closesocket(static_cast<SOCKET>(listen_));
    if (acceptor_.joinable()) acceptor_.join();
}

void WebDavServer::accept_loop() {
    while (running_.load()) {
        SOCKET c = accept(static_cast<SOCKET>(listen_), nullptr, nullptr);
        if (c == INVALID_SOCKET) { if (!running_.load()) break; Sleep(50); continue; }
        if (clients_.load() >= 32) { closesocket(c); continue; }
        clients_.fetch_add(1);
        std::thread([this, c] { serve(static_cast<uintptr_t>(c)); clients_.fetch_sub(1); }).detach();
    }
}

void WebDavServer::serve(uintptr_t sock) {
    SOCKET s = static_cast<SOCKET>(sock);
    DWORD to = 120000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&to), sizeof(to));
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
        path = url_decode(path);
        Target t;
        const std::vector<Share> shared = shares();
        bool ok_path = path.rfind(pre, 0) == 0 && (path.size() == pre.size() || path[pre.size()] == '/') &&
                       map_path(path.substr(pre.size()), shared, t);
        std::string out;

        if (!enabled_.load() || !ok_path) {
            drain();
            out = response(!enabled_.load() ? 403 : 404, !enabled_.load() ? "Forbidden" : "Not Found");
            send_all(s, out);
            break;
        }
        // href of the target, as the client should see it.
        std::string href = pre + "/";
        for (size_t i = 0; i < t.segs.size(); ++i) href += url_encode_segment(t.segs[i]) + (i + 1 < t.segs.size() ? "/" : "");
        std::error_code ec;

        // macOS's AppleDouble ("._name") and Finder files: kept in memory, never on the Windows
        // drive. macOS writes one next to a file before opening it and reads it back; when that
        // read failed it reported the file itself as "no permission".
        if (t.litter) {
            const std::string key = lower(narrow(t.path.wstring()));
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
                        store.put(lower(narrow(d.path.wstring())), std::move(v));
                    }
                    out = response(201, "Created");
                } else out = response(405, "Method Not Allowed");
            }
            if (!send_all(s, out) || close_after) break;
            continue;
        }

        // H5: secrets, WSMac's own files and autostart folders stay out of reach, and no junction
        // or symlink leads off the shared drive, whatever the drive's access.
        const std::vector<fs::path> guarded = protected_paths();
        const ShareUse use = r.method == "DELETE" || r.method == "MOVE" ? ShareUse::Tree
                           : r.method == "COPY"                         ? ShareUse::CopySource
                                                                        : ShareUse::Entry;
        const bool denied = !t.root && r.method != "OPTIONS" && !share_path_allowed(t.path, t.share_root, use, guarded);
        if (test_hook_ && !denied) test_hook_(r.method);

        const bool exists = !denied && (t.root || fs::exists(t.path, ec));
        const bool is_dir = t.root || (exists && fs::is_directory(t.path, ec));

        if (denied) {
            drain();
            out = response(403, "Forbidden");
        } else if (r.method == "OPTIONS") {
            drain();
            out = response(200, "OK", {}, {}, "Allow: OPTIONS, GET, HEAD, PUT, DELETE, MKCOL, COPY, MOVE, PROPFIND, PROPPATCH, LOCK, UNLOCK\r\n");
        } else if (r.method == "PROPFIND") {
            drain();
            if (!exists) {
                out = response(404, "Not Found");
            } else {
                std::string depth = r.header("depth");
                bool children = is_dir && depth != "0";
                std::string body = "<?xml version=\"1.0\" encoding=\"utf-8\"?><D:multistatus xmlns:D=\"DAV:\">";
                if (t.root) {
                    body += prop_entry(pre + "/", "Windows", true, 0, std::time(nullptr));
                    if (children)
                        for (const auto& d : shared) {
                            if (d.access == DriveAccess::Off) continue;
                            const std::string letter = url_encode_segment(d.name);
                            ULARGE_INTEGER fr{}, tot{};
                            GetDiskFreeSpaceExW(d.root.wstring().c_str(), &fr, &tot, nullptr);
                            body += prop_entry(pre + "/" + letter + "/", d.name, true, 0, std::time(nullptr), fr.QuadPart,
                                               tot.QuadPart - fr.QuadPart, true);
                        }
                } else {
                    std::string self_href = href + (is_dir ? "/" : "");
                    std::string name = t.segs.size() == 1 ? t.segs[0] : t.segs.back();
                    uint64_t sz = is_dir ? 0 : fs::file_size(t.path, ec);
                    std::time_t mt = to_time_t(fs::last_write_time(t.path, ec));
                    if (t.segs.size() == 1) {
                        ULARGE_INTEGER fr{}, tot{};
                        GetDiskFreeSpaceExW(t.path.wstring().c_str(), &fr, &tot, nullptr);
                        body += prop_entry(self_href, name, true, 0, mt, fr.QuadPart, tot.QuadPart - fr.QuadPart, true);
                    } else {
                        body += prop_entry(self_href, name, is_dir, sz, mt, 0, 0, false, mime_of(t.path));
                    }
                    if (children) {
                        for (auto it = fs::directory_iterator(t.path, fs::directory_options::skip_permission_denied, ec);
                             !ec && it != fs::directory_iterator(); it.increment(ec)) {
                            std::wstring wn = it->path().filename().wstring();
                            if (is_windows_system(wn)) continue;
                            std::string n = narrow(wn);
                            if (is_mac_litter(n) || is_put_temp(n)) continue;
                            std::error_code e2;
                            bool d = it->is_directory(e2);
                            if (e2) continue;
                            uint64_t fsz = d ? 0 : it->file_size(e2);
                            if (e2) continue;
                            std::time_t m = to_time_t(it->last_write_time(e2));
                            body += prop_entry(href + "/" + url_encode_segment(n) + (d ? "/" : ""), n, d, fsz, m, 0, 0, false,
                                               d ? std::string() : mime_of(it->path()));
                        }
                    }
                }
                body += "</D:multistatus>";
                out = response(207, "Multi-Status", body, "application/xml; charset=utf-8");
            }
        } else if (r.method == "GET" || r.method == "HEAD") {
            drain();
            if (!exists) {
                out = response(404, "Not Found");
            } else if (is_dir) {
                out = response(200, "OK", "<html><body>WSMac: Windows drives for macOS.</body></html>", "text/html");
            } else if (Handle file(CreateFileW(t.path.c_str(), GENERIC_READ, kShareAll, nullptr, OPEN_EXISTING, 0, nullptr));
                       !file.ok() || !handle_allowed(file.h, t.share_root, ShareUse::Entry, guarded)) {
                out = response(file.ok() ? 403 : 404, file.ok() ? "Forbidden" : "Not Found");
            } else {
                LARGE_INTEGER file_size{};
                GetFileSizeEx(file.h, &file_size);
                FILETIME written{};
                GetFileTime(file.h, nullptr, nullptr, &written);
                ULARGE_INTEGER ticks{};
                ticks.LowPart = written.dwLowDateTime;
                ticks.HighPart = written.dwHighDateTime;
                const std::time_t modified = static_cast<std::time_t>((ticks.QuadPart - 116444736000000000ULL) / 10000000ULL);
                uint64_t size = static_cast<uint64_t>(file_size.QuadPart);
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
                    }
                }
                uint64_t len = size ? (to_ - from + 1) : 0;
                std::ostringstream hd;
                hd << "HTTP/1.1 " << (ranged ? "206 Partial Content" : "200 OK") << "\r\nServer: WSM\r\nAccept-Ranges: bytes\r\n"
                   << "Content-Type: " << mime_of(t.path) << "\r\nContent-Length: " << len << "\r\n"
                   << "Last-Modified: " << http_date(modified) << "\r\n";
                if (ranged) hd << "Content-Range: bytes " << from << "-" << to_ << "/" << size << "\r\n";
                hd << "\r\n";
                if (!send_all(s, hd.str())) break;
                if (r.method == "GET" && len) {
                    LARGE_INTEGER at{};
                    at.QuadPart = static_cast<LONGLONG>(from);
                    SetFilePointerEx(file.h, at, nullptr, FILE_BEGIN);
                    std::vector<char> b(1 << 20);
                    uint64_t left = len;
                    bool okw = true;
                    while (left && okw) {
                        DWORD got = 0;
                        if (!ReadFile(file.h, b.data(), static_cast<DWORD>(std::min<uint64_t>(left, b.size())), &got, nullptr) || got == 0) break;
                        okw = send_all(s, b.data(), static_cast<size_t>(got));
                        left -= got;
                    }
                    if (!okw || left) break;   // the client can't trust this connection any more
                }
                if (close_after) break;
                continue;
            }
        } else if (r.method == "PUT") {
            if (t.root || t.segs.size() < 2) {
                drain(); out = response(403, "Forbidden");
            } else if (t.litter) {
                if (!(chunked ? c.read_chunked([](const char*, size_t) { return true; })
                              : c.read_body(clen, [](const char*, size_t) { return true; }))) break;
                out = response(201, "Created");
            } else if (!t.writable()) {
                drain(); out = response(403, "Forbidden");
            } else if (!fs::is_directory(t.path.parent_path(), ec)) {
                drain(); out = response(409, "Conflict");
            } else {
                // Into a temporary file next to the target, then renamed over it: a cancelled or
                // failed upload leaves the old file as it was (TD-22).
                // The temporary file is created, then checked where it really is; the target's
                // final path is its folder plus the target name. The rename is done on the
                // handle, within that same folder.
                const bool existed = exists;
                const std::wstring leaf = t.path.filename().wstring();
                const fs::path tmp = fs::path(t.path.wstring() + L".wsmac-put-" + random_hex16() + L".tmp");
                Handle f(CreateFileW(tmp.c_str(), GENERIC_WRITE | DELETE | FILE_READ_ATTRIBUTES, 0, nullptr, CREATE_NEW,
                                     FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
                const auto target = f.ok() ? sibling_final(f.h, leaf) : std::nullopt;
                // The rename needs the folder as a handle (a bare name is resolved against the
                // current directory); it must be the very folder the temporary file is in.
                Handle dir(CreateFileW(t.path.parent_path().c_str(), FILE_TRAVERSE | FILE_ADD_FILE | FILE_READ_ATTRIBUTES, kShareAll,
                                       nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
                const auto dir_final = dir.ok() ? handle_final_path(dir.h) : std::nullopt;
                const bool same_dir = dir_final && target && fs::path(*target).parent_path() == fs::path(*dir_final);
                const bool placed = same_dir && handle_allowed(f.h, t.share_root, ShareUse::Entry, guarded) &&
                                    share_final_allowed(*target, t.share_root, ShareUse::Entry, guarded);
                bool wrote = placed;
                auto write = [&](const char* p, size_t n) {
                    DWORD put = 0;
                    wrote = wrote && WriteFile(f.h, p, static_cast<DWORD>(n), &put, nullptr) && put == n;
                    return true;
                };
                const bool got = chunked ? c.read_chunked(write) : c.read_body(clen, write);
                const bool renamed = f.ok() && got && wrote && FlushFileBuffers(f.h) && rename_by_handle(f.h, dir.h, leaf, true);
                if (f.ok() && !renamed) delete_by_handle(f.h);
                if (!got) break;
                if (!renamed) out = response(403, "Forbidden");
                else out = existed ? response(204, "No Content") : response(201, "Created");
            }
        } else if (r.method == "DELETE") {
            drain();
            if (t.root || t.segs.size() < 2) out = response(403, "Forbidden");
            else if (t.litter) out = response(204, "No Content");
            else if (!t.writable()) out = response(403, "Forbidden");
            else if (!exists) out = response(404, "Not Found");
            else if (Handle entry(open_entry(t.path, DELETE | FILE_READ_ATTRIBUTES));
                     !entry.ok() || !handle_allowed(entry.h, t.share_root, ShareUse::Tree, guarded)) {
                out = response(403, "Forbidden");
            } else {
                FILE_BASIC_INFO info{};
                GetFileInformationByHandleEx(entry.h, FileBasicInfo, &info, sizeof(info));
                bool ok;
                if (!(info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                    ok = delete_by_handle(entry.h);   // a file, or a link itself (never what it points to)
                } else {
                    // A real folder: remove_all never descends into junctions or symlinks, and
                    // the guest cannot put a protected folder under it (MOVE of one is refused).
                    fs::remove_all(t.path, ec);
                    ok = !ec;
                }
                out = ok ? response(204, "No Content") : response(403, "Forbidden");
            }
        } else if (r.method == "MKCOL") {
            drain();
            if (t.root || t.segs.size() < 2 || t.litter || !t.writable()) out = response(403, "Forbidden");
            else if (exists) out = response(405, "Method Not Allowed");
            else if (!fs::is_directory(t.path.parent_path(), ec)) out = response(409, "Conflict");
            else if (!CreateDirectoryW(t.path.c_str(), nullptr)) out = response(403, "Forbidden");
            else {
                Handle dir(open_entry(t.path, DELETE | FILE_READ_ATTRIBUTES));
                const bool ok = dir.ok() && !is_reparse(dir.h) && handle_allowed(dir.h, t.share_root, ShareUse::Entry, guarded);
                if (dir.ok() && !ok) delete_by_handle(dir.h);
                out = ok ? response(201, "Created") : response(403, "Forbidden");
            }
        } else if (r.method == "MOVE" || r.method == "COPY") {
            drain();
            Target d;
            bool overwrite = lower(r.header("overwrite")) != "f";
            if (t.root || t.segs.size() < 2 || !dest_target(r, token_, shared, d) || d.root || d.segs.size() < 2) {
                out = response(403, "Forbidden");
            } else if (t.litter || d.litter) {
                out = response(201, "Created");
            } else if (!d.writable() || (r.method == "MOVE" && !t.writable()) ||
                       !share_path_allowed(d.path, d.share_root, ShareUse::Tree, guarded)) {
                out = response(403, "Forbidden");
            } else if (!exists) {
                out = response(404, "Not Found");
            } else {
                bool dest_existed = fs::exists(d.path, ec);
                if (dest_existed && !overwrite) {
                    out = response(412, "Precondition Failed");
                } else {
                    if (dest_existed) fs::remove_all(d.path, ec);
                    ec.clear();
                    bool ok;
                    if (r.method == "MOVE") {
                        // The source as itself and the destination folder, both checked on their
                        // handles; the rename happens on the source handle, into that folder.
                        Handle from(open_entry(t.path, DELETE | FILE_READ_ATTRIBUTES));
                        Handle into(CreateFileW(d.path.parent_path().c_str(), FILE_TRAVERSE | FILE_ADD_FILE | FILE_ADD_SUBDIRECTORY | FILE_READ_ATTRIBUTES,
                                                kShareAll, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
                        const auto into_final = into.ok() ? handle_final_path(into.h) : std::nullopt;
                        ok = from.ok() && into_final && handle_allowed(from.h, t.share_root, ShareUse::Tree, guarded) &&
                             share_final_allowed(*into_final + L"\\" + d.path.filename().wstring(), d.share_root, ShareUse::Tree, guarded) &&
                             rename_by_handle(from.h, into.h, d.path.filename().wstring(), false);
                    } else {
                        ok = copy_verified(t.path, d.path, t.share_root, d.share_root, guarded);
                        if (!ok) fs::remove_all(d.path, ec);   // what was copied before the refusal
                    }
                    out = !ok ? response(409, "Conflict") : dest_existed ? response(204, "No Content") : response(201, "Created");
                }
            }
        } else if (r.method == "PROPPATCH" && !t.root && !t.writable()) {
            drain();
            out = response(403, "Forbidden");
        } else if (r.method == "PROPPATCH") {
            drain();
            std::string body = "<?xml version=\"1.0\" encoding=\"utf-8\"?><D:multistatus xmlns:D=\"DAV:\"><D:response><D:href>" +
                               xml_escape(href) + "</D:href><D:propstat><D:prop/><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response></D:multistatus>";
            out = response(207, "Multi-Status", body, "application/xml; charset=utf-8");
        } else if (r.method == "LOCK" && !exists && !t.root && !t.writable()) {
            drain();
            out = response(403, "Forbidden");   // LOCK on a new name would create it
        } else if (r.method == "LOCK") {
            drain();
            // Locks are advisory only (one user, one Mac); macOS needs class 2 to mount read-write.
            char tok[64];
            snprintf(tok, sizeof(tok), "opaquelocktoken:wsm-%08lx-%08lx", static_cast<unsigned long>(GetTickCount()),
                     static_cast<unsigned long>(reinterpret_cast<uintptr_t>(&c) & 0xffffffff));
            std::string body = std::string("<?xml version=\"1.0\" encoding=\"utf-8\"?><D:prop xmlns:D=\"DAV:\"><D:lockdiscovery><D:activelock>") +
                               "<D:locktype><D:write/></D:locktype><D:lockscope><D:exclusive/></D:lockscope><D:depth>0</D:depth>" +
                               "<D:timeout>Second-3600</D:timeout><D:locktoken><D:href>" + tok + "</D:href></D:locktoken>" +
                               "</D:activelock></D:lockdiscovery></D:prop>";
            bool locked = true;
            if (!exists && !t.root && !t.litter && t.segs.size() >= 2 && fs::is_directory(t.path.parent_path(), ec)) {
                // LOCK on a new name creates it.
                Handle made(CreateFileW(t.path.c_str(), GENERIC_WRITE | DELETE | FILE_READ_ATTRIBUTES, 0, nullptr, CREATE_NEW,
                                        FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
                if (made.ok() && !handle_allowed(made.h, t.share_root, ShareUse::Entry, guarded)) {
                    delete_by_handle(made.h);
                    locked = false;
                }
            }
            out = locked ? response(200, "OK", body, "application/xml; charset=utf-8", std::string("Lock-Token: <") + tok + ">\r\n")
                         : response(403, "Forbidden");
        } else if (r.method == "UNLOCK") {
            drain();
            out = response(204, "No Content");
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
    closesocket(s);
}

} // namespace wsm::runtime
