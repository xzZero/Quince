#include "wsmac/cli.hpp"

#include "wsm/product.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>
#include <shlobj.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <thread>

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")

namespace wsmac {
namespace {

namespace fs = std::filesystem;

constexpr const char* kStart = "# >>> wsmac >>>";
constexpr const char* kEnd = "# <<< wsmac <<<";

std::optional<std::string> read_bytes(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return std::nullopt;
    return std::string(std::istreambuf_iterator<char>(in), {});
}

// A file that may be absent. exists=false: no file. nullopt: it exists but is not a plain file we
// can read (a symlink or other reparse point, a folder, locked, no access); the caller writes
// nothing then, so a link is never replaced and an unreadable config is never overwritten.
struct FileText { bool exists = false; std::string bytes; };
std::optional<FileText> read_file(const fs::path& p, std::ostream& err) {
    std::error_code ec;
    const auto st = fs::symlink_status(p, ec);
    if (ec && st.type() != fs::file_type::not_found) { err << "wsmac: cannot check " << p.string() << "\n"; return std::nullopt; }
    if (st.type() == fs::file_type::not_found) return FileText{};
    const DWORD attrs = GetFileAttributesW(p.c_str());
    if (st.type() != fs::file_type::regular || attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) {
        err << "wsmac: " << p.string() << " is a link or not a plain file; add the wsmac entry by hand\n";
        return std::nullopt;
    }
    auto bytes = read_bytes(p);
    if (!bytes) { err << "wsmac: cannot read " << p.string() << "; nothing was changed\n"; return std::nullopt; }
    return FileText{true, std::move(*bytes)};
}

// ssh expands %-tokens in these values; %% is a literal %.
std::string ssh_escape(const std::string& s) {
    std::string out;
    for (char c : s) out += c == '%' ? std::string("%%") : std::string(1, c);
    return out;
}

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

// Writes through a temp file and a rename, so a failure never leaves half a file.
bool write_bytes(const fs::path& p, const std::string& s, std::ostream& err) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    const fs::path tmp = p.wstring() + L".wsmac-tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << s;
        if (!out) { err << "wsmac: cannot write " << p.string() << "\n"; return false; }
    }
    if (!MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        fs::remove(tmp, ec);
        err << "wsmac: cannot replace " << p.string() << "\n";
        return false;
    }
    return true;
}

// The text without WSMac's block (start marker line through end marker line); unchanged if absent.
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

fs::path backup_of(const fs::path& p) { return p.wstring() + L".wsmac-backup"; }   // the original bytes
fs::path absent_of(const fs::path& p) { return p.wstring() + L".wsmac-none"; }     // there was no file

} // namespace

std::string wsmac_profile_guid() {
    // UUIDv5 (RFC 4122): SHA-1 of a fixed WSMac namespace and the default instance's name (kVmName).
    static const unsigned char ns[16] = {0x3c, 0x7e, 0x1a, 0x52, 0x9d, 0x41, 0x4f, 0x0b,
                                         0x8e, 0x26, 0x5a, 0x77, 0xc1, 0x0d, 0x93, 0x64};
    std::string data(reinterpret_cast<const char*>(ns), sizeof(ns));
    data += wsm::product::kVmName;
    unsigned char h[20]{};
    BCryptHash(BCRYPT_SHA1_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(data.data()), static_cast<ULONG>(data.size()), h, sizeof(h));
    h[6] = static_cast<unsigned char>((h[6] & 0x0f) | 0x50);
    h[8] = static_cast<unsigned char>((h[8] & 0x3f) | 0x80);
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out = "{";
    for (int i = 0; i < 16; ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) out += '-';
        out += kHex[h[i] >> 4];
        out += kHex[h[i] & 15];
    }
    return out + "}";
}

std::optional<IntegratePaths> integrate_paths(const std::string& root, const fs::path& exe, std::ostream& err) {
    const auto known = [](REFKNOWNFOLDERID id) {
        PWSTR raw = nullptr;
        fs::path out;
        if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &raw)) && raw) out = raw;
        CoTaskMemFree(raw);
        return out;
    };
    // Test seam (F2 incident, L-226): the known folders ignore USERPROFILE, so a T2 run with a temp
    // profile wrote the real ~/.ssh/config. WSMAC_TEST_PROFILE_DIR replaces both folders.
    fs::path profile, local;
    if (const DWORD n = GetEnvironmentVariableW(L"WSMAC_TEST_PROFILE_DIR", nullptr, 0); n > 0) {
        std::wstring dir(n, L'\0');
        dir.resize(GetEnvironmentVariableW(L"WSMAC_TEST_PROFILE_DIR", dir.data(), n));
        profile = dir;
        local = profile / "AppData" / "Local";
    } else {
        profile = known(FOLDERID_Profile);
        local = known(FOLDERID_LocalAppData);
    }
    if (profile.empty() || !profile.is_absolute() || local.empty() || !local.is_absolute()) {
        err << "wsmac: cannot find your user profile or local app data folder\n";
        return std::nullopt;
    }
    IntegratePaths p;
    p.ssh_config = profile / ".ssh" / "config";
    p.fragment = local / "Microsoft" / "Windows Terminal" / "Fragments" / "WSMac" / "wsmac.json";
    p.exe = exe;
    // L-317: every instance with a guest key, by name: the default place first, then the others.
    const auto host_of = [](const wsm::runtime::VmPaths& vm) {
        const std::string key = wsm::runtime::ssh_private_key_path(vm);
        return IntegrateHost{vm.name, key.empty() ? fs::path() : fs::path(key), key.empty() ? fs::path() : vm.guest_dir() / "known_hosts"};
    };
    p.hosts.push_back(host_of(wsm::runtime::VmPaths{root, wsm::product::kVmName}));
    std::vector<std::string> names;
    std::error_code ec;
    for (fs::directory_iterator it(fs::path(root) / "runtime" / "config" / "instances", ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (it->is_directory(ec) && wsm::runtime::valid_instance_name(name) && name != wsm::product::kVmName) names.push_back(name);
    }
    std::sort(names.begin(), names.end());
    for (const auto& name : names) p.hosts.push_back(host_of(wsm::runtime::VmPaths{root, name}));
    p.instance = wsm::runtime::default_instance(root);
    for (const auto& h : p.hosts)
        if (h.instance == p.instance) { p.key = h.key; p.known_hosts = h.known_hosts; }
    p.hosts.erase(std::remove_if(p.hosts.begin(), p.hosts.end(), [](const IntegrateHost& h) { return h.key.empty(); }), p.hosts.end());
    return p;
}

bool integrate(const IntegratePaths& p, std::ostream& err) {
    if (p.exe.empty() || p.key.empty() || p.known_hosts.empty()) {
        err << "wsmac: the guest SSH key is missing. Finish WSMac setup first.\n";
        return false;
    }
    // ssh config: back up the original once, then put exactly one block before the first host.
    const auto current = read_file(p.ssh_config, err);
    if (!current) return false;
    const std::string& text = current->bytes;
    std::error_code ec;
    if (find_line(text, kStart) == std::string::npos && !fs::exists(backup_of(p.ssh_config), ec) &&
        !fs::exists(absent_of(p.ssh_config), ec)) {
        if (!write_bytes(current->exists ? backup_of(p.ssh_config) : absent_of(p.ssh_config), text, err)) return false;
    }
    const std::string eol = text.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    // The proxy is named after the instance (L-317): it refuses another one instead of letting ssh
    // meet a host key or account that is not this entry's.
    const auto host = [&](const std::string& alias, const std::string& instance, const fs::path& key, const fs::path& known_hosts) {
        return "Host " + alias + eol + "    HostName " + alias + eol + "    User wsm" + eol +
               "    ProxyCommand \"" + ssh_escape(p.exe.string()) + "\" --ssh-proxy" + (instance.empty() ? "" : " " + instance) + eol +
               "    IdentityFile \"" + ssh_escape(key.string()) + "\"" + eol + "    IdentitiesOnly yes" + eol +
               "    UserKnownHostsFile \"" + ssh_escape(known_hosts.string()) + "\"" + eol +
               "    HostKeyAlias " + wsm::product::kGuestHostKeyAlias + eol;
    };
    std::string block = std::string(kStart) + eol + host("wsmac", p.instance, p.key, p.known_hosts);
    for (const auto& h : p.hosts)
        if (!h.key.empty() && !h.known_hosts.empty()) block += host("wsmac-" + h.instance, h.instance, h.key, h.known_hosts);
    block += std::string(kEnd) + eol;
    std::string kept = strip_block(text);
    std::string next;
    if (const size_t at = block_position(kept); at != std::string::npos) {
        next = kept.substr(0, at) + block + kept.substr(at);
    } else {
        if (!kept.empty() && kept.back() != '\n') kept += eol;
        next = kept + block;
    }
    if (!write_bytes(p.ssh_config, next, err)) return false;

    // Windows Terminal: WSMac's own fragment file; settings.json is never edited.
    const nlohmann::json frag = {{"profiles", nlohmann::json::array({{{"name", "WSMac (macOS)"}, {"guid", wsmac_profile_guid()},
                                                                      {"commandline", "\"" + p.exe.string() + "\""},
                                                                      {"startingDirectory", "%USERPROFILE%"}}})}};
    return write_bytes(p.fragment, frag.dump(2) + "\n", err);
}

bool integrate_remove(const IntegratePaths& p, std::ostream& err) {
    std::error_code ec;
    const auto file = read_file(p.ssh_config, err);
    if (!file) return false;
    const auto backup_file = read_file(backup_of(p.ssh_config), err);
    if (!backup_file) return false;
    const std::optional<std::string> current = file->exists ? std::optional<std::string>(file->bytes) : std::nullopt;
    const std::optional<std::string> backup = backup_file->exists ? std::optional<std::string>(backup_file->bytes) : std::nullopt;
    const std::string stripped = strip_block(current.value_or(""));
    const bool was_absent = fs::exists(absent_of(p.ssh_config), ec);
    bool ok = true;
    if (backup) {
        // Unchanged since integrate (but for the line end added before the block): the original bytes.
        const bool untouched = stripped == *backup || stripped == *backup + "\n" || stripped == *backup + "\r\n";
        ok = write_bytes(p.ssh_config, untouched ? *backup : stripped, err);
    } else if (was_absent) {
        if (stripped.empty()) fs::remove(p.ssh_config, ec);
        else ok = write_bytes(p.ssh_config, stripped, err);
    } else if (current && stripped != *current) {
        ok = write_bytes(p.ssh_config, stripped, err);
    }
    if (ok) {
        fs::remove(backup_of(p.ssh_config), ec);
        fs::remove(absent_of(p.ssh_config), ec);
    }
    fs::remove(p.fragment, ec);
    fs::remove(p.fragment.parent_path(), ec);   // only when empty
    return ok;
}

int relay_ssh(void* in, void* out, uint16_t port) {
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 255;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (s == INVALID_SOCKET || connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        if (s != INVALID_SOCKET) closesocket(s);
        WSACleanup();
        return 255;
    }
    std::thread up([&] {   // stdin -> guest sshd; EOF half-closes the connection
        char buf[65536];
        DWORD n = 0;
        while (ReadFile(in, buf, sizeof(buf), &n, nullptr) && n)
            for (DWORD sent = 0; sent < n;) {
                const int r = send(s, buf + sent, static_cast<int>(n - sent), 0);
                if (r <= 0) return;
                sent += static_cast<DWORD>(r);
            }
        shutdown(s, SD_SEND);
    });
    char buf[65536];
    for (int r; (r = recv(s, buf, sizeof(buf), 0)) > 0;) {   // guest sshd -> stdout
        DWORD done = 0;
        if (!WriteFile(out, buf, static_cast<DWORD>(r), &done, nullptr)) break;
    }
    // ssh may keep stdin open after the server closed: cancel the read until the thread ends.
    // Win32-OpenSSH's stdin is an overlapped pipe, whose read only CancelIoEx stops (L-231).
    while (WaitForSingleObject(up.native_handle(), 50) == WAIT_TIMEOUT) {
        CancelSynchronousIo(up.native_handle());
        CancelIoEx(in, nullptr);
    }
    up.join();
    closesocket(s);
    WSACleanup();
    return 0;
}

} // namespace wsmac
