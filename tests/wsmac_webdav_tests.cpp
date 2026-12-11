// WebDAV share policy (TD-06) and atomic PUT (TD-22).
#include "wsm/share_policy.hpp"
#include "wsm/webdav_server.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;
using wsm::runtime::DriveAccess;

namespace {

uint16_t g_port = 0;

SOCKET connect_server() {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(g_port);
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a));
    DWORD to = 5000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&to), sizeof(to));
    return s;
}

// One request on its own connection; returns the whole response.
std::string req(const std::string& method, const std::string& path, const std::string& extra = {},
                const std::string& body = {}) {
    SOCKET s = connect_server();
    std::string r = method + " " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n" + extra +
                    (extra.empty() ? "" : "\r\n") + "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
    send(s, r.data(), static_cast<int>(r.size()), 0);
    std::string out;
    char buf[4096];
    for (int k; (k = recv(s, buf, sizeof(buf), 0)) > 0;) out.append(buf, static_cast<size_t>(k));
    closesocket(s);
    return out;
}

std::string put(const std::string& path, const std::string& body) { return req("PUT", path, {}, body); }

int status(const std::string& response) {
    return response.size() > 12 ? std::atoi(response.substr(9, 3).c_str()) : 0;
}

// Announces content_length bytes, sends fewer, then disconnects (a cancelled copy).
void put_truncated(const std::string& path, size_t content_length, const std::string& sent) {
    SOCKET s = connect_server();
    std::string r = "PUT " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: " + std::to_string(content_length) +
                    "\r\n\r\n" + sent;
    send(s, r.data(), static_cast<int>(r.size()), 0);
    shutdown(s, SD_BOTH);
    closesocket(s);
    Sleep(500);   // let the server see the disconnect and clean up
}

std::string slurp(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

int count_matching(const fs::path& dir, const std::string& needle) {
    int n = 0;
    for (const auto& e : fs::directory_iterator(dir))
        if (e.path().filename().string().find(needle) != std::string::npos) ++n;
    return n;
}

} // namespace

int main() {
    WSADATA w{};
    WSAStartup(MAKEWORD(2, 2), &w);
    const fs::path base = fs::temp_directory_path() / ("wsmac-webdav-" + std::to_string(GetCurrentProcessId()));
    const fs::path tmpA = base / "A", tmpB = base / "B";
    fs::remove_all(base);
    fs::create_directories(tmpA);
    fs::create_directories(tmpB);
    { std::ofstream(tmpB / "keep.txt") << "keep"; }

    wsm::runtime::WebDavServer server(0, "t");
    const fs::path tmpS = base / "WSMac-share";
    fs::create_directories(tmpS);
    { std::ofstream(tmpS / "in share.txt") << "shared"; }
    server.set_policy([&] {
        return std::vector<wsm::runtime::Share>{{"T", tmpA, DriveAccess::ReadWrite}, {"R", tmpB, DriveAccess::ReadOnly},
                                                {"WSMac-share", tmpS, DriveAccess::ReadWrite}};
    });
    std::string err;
    CHECK(server.start(err));
    g_port = server.port();
    CHECK(g_port != 0);

    CHECK(status(put("/t/T/new.txt", "hello")) == 201 && slurp(tmpA / "new.txt") == "hello");
    CHECK(status(put("/t/R/x.txt", "x")) == 403 && !fs::exists(tmpB / "x.txt"));
    CHECK(status(req("DELETE", "/t/R/keep.txt")) == 403 && fs::exists(tmpB / "keep.txt"));
    CHECK(status(req("MOVE", "/t/T/new.txt", "Destination: /t/R/moved.txt")) == 403 && fs::exists(tmpA / "new.txt"));
    CHECK(status(req("COPY", "/t/T/new.txt", "Destination: /t/R/copied.txt")) == 403);
    CHECK(status(req("MOVE", "/t/R/keep.txt", "Destination: /t/T/keep.txt")) == 403);   // source read-only
    CHECK(status(req("MKCOL", "/t/R/dir")) == 403);
    CHECK(status(req("LOCK", "/t/R/locked.txt")) == 403 && !fs::exists(tmpB / "locked.txt"));
    CHECK(status(req("PROPPATCH", "/t/R/keep.txt")) == 403);
    CHECK(status(req("GET", "/t/R/keep.txt")) == 200);                                   // reads still work
    CHECK(status(req("PROPFIND", "/t/C/", "Depth: 0")) == 404);                          // not shared
    CHECK(status(req("GET", "/t/WSMac-share/in%20share.txt")) == 200);                    // a folder share by name
    CHECK(status(req("GET", "/t/wsmac-SHARE/in%20share.txt")) == 200);
    CHECK(status(req("GET", "/t/WSMac/in%20share.txt")) == 404);                         // outside every share
    // Review item 10: macOS's AppleDouble files live in memory, at most 64 MiB; the oldest go first.
    const std::string mib(1 << 20, 'd');
    for (int i = 0; i < 70; ++i) CHECK(status(put("/t/T/._big-" + std::to_string(i), mib)) == 201);
    CHECK(status(req("GET", "/t/T/._big-0")) == 404 && status(req("GET", "/t/T/._big-5")) == 404);
    CHECK(status(req("GET", "/t/T/._big-69")) == 200 && status(req("GET", "/t/T/._big-10")) == 200);
    CHECK(status(put("/t/T/._big-10", "small")) == 204);                                 // replaced, not evicted twice
    for (int i = 0; i < 70; ++i) req("DELETE", "/t/T/._big-" + std::to_string(i));
    // Review item 5: names Win32 would change or treat as devices never map.
    CHECK(status(req("GET", "/t/T/...")) == 404 && status(req("GET", "/t/T/.%20.")) == 404);
    CHECK(status(put("/t/T/CON", "x")) == 404 && status(put("/t/T/nul.txt", "x")) == 404);
    CHECK(status(req("GET", "/t/T/Com1.log")) == 404 && status(req("GET", "/t/T/lpt9")) == 404);
    CHECK(status(req("GET", "/t/T/aux%20.txt")) == 404);
    CHECK(status(put("/t/T/console.txt", "x")) == 201);                                  // only exact device names
    // ...and DELETE, MOVE and COPY never act on a share root.
    CHECK(status(req("DELETE", "/t/T/")) == 403 && fs::exists(tmpA / "console.txt"));
    CHECK(status(req("MOVE", "/t/T/", "Destination: /t/T/moved/")) == 403);
    CHECK(status(req("COPY", "/t/T/", "Destination: /t/T/copied/")) == 403);
    CHECK(status(req("MOVE", "/t/T/console.txt", "Destination: /t/R/")) == 403 && fs::exists(tmpA / "console.txt"));
    CHECK(wsm::runtime::safe_path_segment("a b.txt") && !wsm::runtime::safe_path_segment(". .") &&
          !wsm::runtime::safe_path_segment("PRN.tar.gz") && wsm::runtime::safe_path_segment("PRNX"));
    const auto root = req("PROPFIND", "/t/", "Depth: 1");
    CHECK(status(root) == 207 && root.find("/t/T/") != std::string::npos && root.find("/t/R/") != std::string::npos &&
          root.find("/t/C/") == std::string::npos);

    { std::ofstream(tmpA / "doc.txt") << "original"; }
    put_truncated("/t/T/doc.txt", 100, "partial");
    CHECK(slurp(tmpA / "doc.txt") == "original");   // temp+rename
    CHECK(count_matching(tmpA, ".wsmac-put-") == 0);
    CHECK(status(put("/t/T/doc.txt", "replaced")) == 204 && slurp(tmpA / "doc.txt") == "replaced");
    { std::ofstream(tmpA / "doc.txt.wsmac-put-0123456789abcdef.tmp") << "left over"; }
    const auto listing = req("PROPFIND", "/t/T/", "Depth: 1");
    CHECK(listing.find("doc.txt<") != std::string::npos && listing.find(".wsmac-put-") == std::string::npos);

    // H5: the WSMac root, secrets and autostart folders are never served, for reads or writes,
    // whatever the drive choices; nor is anything a junction reaches outside the drive.
    const fs::path prot = tmpA / "data" / "protected-root";
    fs::create_directories(prot / "config");
    { std::ofstream(prot / "config" / "api-token") << "secret"; }
    server.set_protected_paths({prot, tmpA / ".wsmacconfig"});
    CHECK(status(req("GET", "/t/T/data/protected-root/config/api-token")) == 403);
    CHECK(status(req("GET", "/t/T/DATA/Protected-ROOT/CONFIG/api-token")) == 403);       // case
    CHECK(status(req("GET", "/t/T/data/protected-root./config/api-token")) == 403);      // Win32 trailing dot
    CHECK(status(req("GET", "/t/T/data/protected-root%20/config/api-token")) == 403);    // Win32 trailing space
    CHECK(status(req("PROPFIND", "/t/T/data/protected-root/", "Depth: 1")) == 403);
    CHECK(status(put("/t/T/data/protected-root/config/vm.toml", "x")) == 403 && !fs::exists(prot / "config" / "vm.toml"));
    CHECK(status(put("/t/T/.wsmacconfig", "x")) == 403 && !fs::exists(tmpA / ".wsmacconfig"));   // not there yet
    CHECK(status(req("MKCOL", "/t/T/data/protected-root/new")) == 403);
    CHECK(status(req("LOCK", "/t/T/data/protected-root/new.txt")) == 403 && !fs::exists(prot / "new.txt"));
    CHECK(status(req("DELETE", "/t/T/data")) == 403 && fs::exists(prot / "config" / "api-token"));   // holds it
    CHECK(status(req("MOVE", "/t/T/data", "Destination: /t/T/data2")) == 403 && fs::exists(prot));
    CHECK(status(req("COPY", "/t/T/data", "Destination: /t/T/data3")) == 403 && !fs::exists(tmpA / "data3"));
    CHECK(status(req("MOVE", "/t/T/doc.txt", "Destination: /t/T/data/protected-root/doc.txt")) == 403);
    CHECK(status(req("GET", "/t/T/doc.txt")) == 200);                                       // the rest still works
    // Review item 6: a protected path that cannot be resolved (here an invalid name) denies.
    server.set_protected_paths({prot, tmpA / ".wsmacconfig", tmpA / "bad<name"});
    CHECK(status(req("GET", "/t/T/doc.txt")) == 403);
    server.set_protected_paths({prot, tmpA / ".wsmacconfig", fs::path(L"\\\\no-such-server\\share\\x")});
    CHECK(status(req("GET", "/t/T/doc.txt")) == 200);                                       // UNC: no share reaches it
    server.set_protected_paths({prot, tmpA / ".wsmacconfig"});
    wchar_t short_buf[MAX_PATH]{};
    const DWORD short_len = GetShortPathNameW(prot.c_str(), short_buf, MAX_PATH);
    const std::wstring short_name = fs::path(std::wstring(short_buf, short_len)).filename().wstring();
    if (short_len && short_name != L"protected-root") {                                     // 8.3 names enabled
        CHECK(status(req("GET", "/t/T/data/" + fs::path(short_name).string() + "/config/api-token")) == 403);
    } else {
        std::cout << "note: no 8.3 names on this volume; short-name bypass not exercised\n";
    }
    auto junction = [](const fs::path& link, const fs::path& target) {
        return std::system(("mklink /J \"" + link.string() + "\" \"" + target.string() + "\" >NUL").c_str()) == 0;
    };
    CHECK(junction(tmpA / "link", prot));                                                   // into the protected root
    CHECK(status(req("GET", "/t/T/link/config/api-token")) == 403);
    CHECK(junction(tmpA / "out", tmpB));                                                    // off the shared drive
    CHECK(status(req("GET", "/t/T/out/keep.txt")) == 403);
    CHECK(status(put("/t/T/out/new.txt", "x")) == 403 && !fs::exists(tmpB / "new.txt"));
    fs::create_directories(tmpA / "tree");
    CHECK(junction(tmpA / "tree" / "j", tmpB));                                             // COPY would follow it
    CHECK(status(req("COPY", "/t/T/tree", "Destination: /t/T/tree2")) == 403 && !fs::exists(tmpA / "tree2"));

    // Review item 1: a folder swapped for a junction after the path check (the test hook runs
    // between the check and the I/O) never redirects a read, write, move, copy or delete.
    const fs::path swap = tmpA / "swap";
    fs::create_directories(swap / "config");
    { std::ofstream(swap / "config" / "api-token") << "decoy"; }
    const fs::path parked = tmpA / "swap-parked";
    auto swap_now = [&](const fs::path& where, const fs::path& target) {
        server.set_test_hook([&, where, target](const std::string&) {
            const fs::path w = where, tg = target;   // clearing the hook destroys these captures
            server.set_test_hook({});
            std::error_code e;
            fs::rename(w, parked, e);
            junction(w, tg);
        });
    };
    auto unswap = [&](const fs::path& where) {
        server.set_test_hook({});
        std::error_code e;
        if (fs::is_directory(parked, e)) {
            RemoveDirectoryW(where.c_str());   // the junction itself, never its target
            fs::rename(parked, where, e);
        }
    };
    const std::string secret_body = "secret";
    swap_now(swap, prot);
    auto stolen = req("GET", "/t/T/swap/config/api-token");
    unswap(swap);
    CHECK(status(stolen) == 403 && stolen.find(secret_body) == std::string::npos);
    swap_now(swap, prot);
    CHECK(status(put("/t/T/swap/config/vm.toml", "x")) == 403);
    unswap(swap);
    CHECK(!fs::exists(prot / "config" / "vm.toml") && count_matching(prot / "config", ".wsmac-put-") == 0);
    swap_now(swap, prot);
    CHECK(status(req("MOVE", "/t/T/doc.txt", "Destination: /t/T/swap/config/doc.txt")) != 201);
    unswap(swap);
    CHECK(!fs::exists(prot / "config" / "doc.txt") && fs::exists(tmpA / "doc.txt"));
    swap_now(swap, prot);
    CHECK(status(req("LOCK", "/t/T/swap/config/new.lock")) == 403);
    unswap(swap);
    CHECK(!fs::exists(prot / "config" / "new.lock"));
    swap_now(swap, prot);
    CHECK(status(req("MKCOL", "/t/T/swap/config/newdir")) == 403);
    unswap(swap);
    CHECK(!fs::exists(prot / "config" / "newdir"));
    swap_now(swap, prot);
    CHECK(status(req("DELETE", "/t/T/swap/config/api-token")) == 403);
    unswap(swap);
    CHECK(fs::exists(prot / "config" / "api-token"));
    fs::create_directories(tmpA / "csrc" / "inner");
    { std::ofstream(tmpA / "csrc" / "inner" / "a.txt") << "a"; }
    swap_now(tmpA / "csrc" / "inner", prot);
    CHECK(status(req("COPY", "/t/T/csrc", "Destination: /t/T/cdst")) != 201);
    unswap(tmpA / "csrc" / "inner");
    CHECK(!fs::exists(tmpA / "cdst" / "inner" / "config" / "api-token"));
    // Without a swap the same requests work.
    CHECK(status(req("GET", "/t/T/swap/config/api-token")) == 200);
    CHECK(status(put("/t/T/swap/config/new.txt", "fine")) == 201 && slurp(swap / "config" / "new.txt") == "fine");
    CHECK(status(put("/t/T/swap/config/new.txt", "again")) == 204 && slurp(swap / "config" / "new.txt") == "again");
    CHECK(status(req("MOVE", "/t/T/swap/config/new.txt", "Destination: /t/T/moved.txt")) == 201 && slurp(tmpA / "moved.txt") == "again");
    CHECK(status(req("COPY", "/t/T/csrc", "Destination: /t/T/cdst2")) == 201 && slurp(tmpA / "cdst2" / "inner" / "a.txt") == "a");
    CHECK(status(req("MKCOL", "/t/T/swap/newdir")) == 201 && fs::is_directory(swap / "newdir"));
    CHECK(status(req("LOCK", "/t/T/swap/new.lock")) == 200 && fs::exists(swap / "new.lock"));
    CHECK(status(req("DELETE", "/t/T/moved.txt")) == 204 && !fs::exists(tmpA / "moved.txt"));
    CHECK(status(req("DELETE", "/t/T/cdst2")) == 204 && !fs::exists(tmpA / "cdst2"));
    server.stop();

    // Owner's share policy (2026-12-07): no whole drive by default, one shared folder (rw).
    using wsm::runtime::ShareEntry;
    const fs::path data_root = base / "root";
    const fs::path expected_default = GetDriveTypeW(L"H:\\") == DRIVE_FIXED || GetDriveTypeW(L"H:\\") == DRIVE_REMOVABLE
        ? fs::path(L"H:\\WSMac-share") : data_root.root_path() / "WSMac-share";
    CHECK(wsm::runtime::default_share_folder(data_root) == expected_default);
    const auto defaults = wsm::runtime::load_shares(data_root);
    CHECK(defaults.size() == 1 && defaults[0].path == expected_default && defaults[0].access == DriveAccess::ReadWrite);
    // Old per-drive choices: explicit ones are kept, C: only when the user had turned it on.
    fs::create_directories(data_root / "runtime" / "config");
    { std::ofstream(data_root / "runtime" / "config" / "shared-drives") << "D off\nE ro\nZ maybe\n"; }
    const auto migrated = wsm::runtime::load_shares(data_root);
    CHECK(migrated.size() == 2 && migrated[1].path == fs::path("E:\\") && migrated[1].access == DriveAccess::ReadOnly);
    { std::ofstream(data_root / "runtime" / "config" / "shared-drives") << "C rw\n"; }
    const auto kept_c = wsm::runtime::load_shares(data_root);
    CHECK(kept_c.size() == 2 && kept_c[1].path == fs::path("C:\\") && kept_c[1].access == DriveAccess::ReadWrite);
    // Saved list: wins over the old file, any folder name survives the round trip.
    const fs::path odd = base / L"Zo\u00eb's share";
    CHECK(wsm::runtime::save_shares(data_root, {{odd, DriveAccess::ReadWrite}, {"C:\\", DriveAccess::ReadOnly}}, err));
    const auto saved = wsm::runtime::load_shares(data_root);
    CHECK(saved.size() == 2 && saved[0].path == odd && saved[1].access == DriveAccess::ReadOnly);
    CHECK(wsm::runtime::save_shares(data_root, {}, err) && wsm::runtime::load_shares(data_root).empty());   // none at all
    // The shares macOS sees: drive roots by letter, folders by name, names unique, off and
    // missing folders left out. C: appears only by explicit opt-in.
    fs::create_directories(base / "a" / "Same");
    fs::create_directories(base / "b" / "Same");
    const auto eff = wsm::runtime::effective_shares({{"C:\\", DriveAccess::ReadWrite}, {base / "a" / "Same", DriveAccess::ReadOnly},
                                                     {base / "b" / "Same", DriveAccess::ReadWrite}, {tmpS, DriveAccess::Off},
                                                     {base / "missing", DriveAccess::ReadWrite}});
    CHECK(eff.size() == 3 && eff[0].name == "C" && eff[0].root == fs::path("C:\\") && eff[0].access == DriveAccess::ReadWrite);
    CHECK(eff[1].name == "Same" && eff[2].name == "Same-2" && eff[2].access == DriveAccess::ReadWrite);
    CHECK(wsm::runtime::is_drive_root("C:\\") && !wsm::runtime::is_drive_root(tmpS));
    // Windows path to the guest's path, only inside a share.
    const std::vector<wsm::runtime::Share> guest_shares{{"WSMac-share", tmpS, DriveAccess::ReadWrite}};
    CHECK(wsm::runtime::share_guest_path(guest_shares, tmpS / "a b" / "c.txt") == "$HOME/Windows/WSMac-share/a b/c.txt");
    CHECK(wsm::runtime::share_guest_path(guest_shares, tmpS) == "$HOME/Windows/WSMac-share");
    CHECK(wsm::runtime::share_guest_path(guest_shares, fs::path(tmpS.wstring() + L"2") / "x").empty());   // prefix trick
    CHECK(wsm::runtime::share_guest_path(guest_shares, base / "elsewhere.txt").empty());
    CHECK(wsm::runtime::share_guest_path(guest_shares, fs::path(base.wstring() + L"\\WSMAC-SHARE\\x")) == "$HOME/Windows/WSMac-share/x");
    // P2 review L1: nested shares map to the deepest one, whatever the list order.
    const std::vector<wsm::runtime::Share> nested{{"C", "C:\\", DriveAccess::ReadOnly}, {"proj", "C:\\proj", DriveAccess::ReadWrite}};
    CHECK(wsm::runtime::share_guest_path(nested, "C:\\proj\\x") == "$HOME/Windows/proj/x");
    CHECK(wsm::runtime::share_guest_path(nested, "C:\\PROJ") == "$HOME/Windows/proj");
    CHECK(wsm::runtime::share_guest_path(nested, "C:\\projects\\y") == "$HOME/Windows/C/projects/y");
    // P2 review L2: names are chosen over the whole list and kept, so a missing folder never
    // hands its name to another share.
    const auto named = wsm::runtime::effective_shares({{base / "gone" / "Same", DriveAccess::ReadWrite},
                                                       {base / "b" / "Same", DriveAccess::ReadWrite}});
    CHECK(named.size() == 1 && named[0].name == "Same-2");
    CHECK(wsm::runtime::save_shares(data_root, {{base / "a" / "Same", DriveAccess::ReadWrite}, {base / "b" / "Same", DriveAccess::ReadOnly}}, err));
    auto kept = wsm::runtime::load_shares(data_root);
    CHECK(kept.size() == 2 && kept[0].name == "Same" && kept[1].name == "Same-2");
    CHECK(wsm::runtime::save_shares(data_root, {{base / "b" / "Same", DriveAccess::ReadOnly}}, err));   // the first one removed
    kept = wsm::runtime::load_shares(data_root);
    CHECK(kept.size() == 1 && kept[0].name == "Same-2");                                          // keeps its name
    CHECK(wsm::runtime::effective_shares(kept)[0].name == "Same-2");
    { std::ofstream(data_root / "runtime" / "config" / "shares", std::ios::trunc) << "rw\tC:\\\n"; }   // an older file, no names
    CHECK(wsm::runtime::load_shares(data_root)[0].name == "C");
    { std::ofstream(data_root / "runtime" / "config" / "shares", std::ios::trunc) << "rw\tC:\\\t..\\evil\n"; }   // a bad saved name
    CHECK(wsm::runtime::load_shares(data_root)[0].name == "C");
    const auto guarded = wsm::runtime::share_protected_paths(base / "root", base / "bin", base / "ui");
    auto guards = [&](auto pred) { return std::any_of(guarded.begin(), guarded.end(), pred); };
    CHECK(guards([&](const fs::path& p) { return p == base / "root"; }) && guards([&](const fs::path& p) { return p == base / "bin"; }) &&
          guards([&](const fs::path& p) { return p == base / "ui"; }));
    CHECK(guards([&](const fs::path& p) { return p == base / "root" / "runtime" / "reims-ctl" / "vms"; }));   // junction target
    CHECK(guards([](const fs::path& p) { return p.filename() == ".wsmacconfig"; }));
    CHECK(guards([](const fs::path& p) { return _wcsicmp(p.filename().c_str(), L"Startup") == 0; }));
    // Review item 4: Start menu programs and PowerShell profiles are protected too...
    CHECK(guards([](const fs::path& p) { return _wcsicmp(p.filename().c_str(), L"Programs") == 0; }));
    CHECK(guards([](const fs::path& p) { return _wcsicmp(p.filename().c_str(), L"WindowsPowerShell") == 0; }));
    CHECK(guards([](const fs::path& p) { return _wcsicmp(p.filename().c_str(), L"PowerShell") == 0; }));
    // Security review L2: with the profile shared, the host's global Git config (it can name a
    // credential helper command) is neither read nor written, nor its folder moved. Paths are only
    // resolved here; no Git config file is opened.
    {
        PWSTR prof = nullptr;
        CHECK(SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &prof)));
        const fs::path profile = prof;
        CoTaskMemFree(prof);
        _putenv_s("XDG_CONFIG_HOME", (base / "xdg").string().c_str());
        const auto with_xdg = wsm::runtime::share_protected_paths(base / "root", base / "bin", base / "ui");
        _putenv_s("XDG_CONFIG_HOME", "");
        using wsm::runtime::ShareUse;
        CHECK(!wsm::runtime::share_path_allowed(profile / ".gitconfig", profile, ShareUse::Entry, with_xdg));
        CHECK(!wsm::runtime::share_path_allowed(profile / ".GITCONFIG", profile, ShareUse::Entry, with_xdg));
        CHECK(!wsm::runtime::share_path_allowed(profile / ".config" / "git" / "config", profile, ShareUse::Entry, with_xdg));
        CHECK(!wsm::runtime::share_path_allowed(profile / ".config" / "git", profile, ShareUse::Entry, with_xdg));
        CHECK(!wsm::runtime::share_path_allowed(profile / ".config", profile, ShareUse::Tree, with_xdg));
        CHECK(wsm::runtime::share_path_allowed(profile / "notes-7f3a.txt", profile, ShareUse::Entry, with_xdg));
        CHECK(!wsm::runtime::share_path_allowed(base / "xdg" / "git" / "config", base, ShareUse::Entry, with_xdg));
    }
    // ...and so are shortcuts on the Desktop (reads and writes), and the Desktop as a whole tree.
    {
        PWSTR desk = nullptr;
        CHECK(SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desk)));
        const fs::path desktop = desk;
        CoTaskMemFree(desk);
        using wsm::runtime::ShareUse;
        CHECK(!wsm::runtime::share_path_allowed(desktop / "App.LNK", desktop.root_path(), ShareUse::Entry, {}));
        CHECK(wsm::runtime::share_path_allowed(desktop / "notes-7f3a.txt", desktop.root_path(), ShareUse::Entry, {}));
        CHECK(!wsm::runtime::share_path_allowed(desktop, desktop.root_path(), ShareUse::Tree, {}));
        CHECK(!wsm::runtime::share_path_allowed(desktop.parent_path(), desktop.root_path(), ShareUse::Tree, {}));
    }
    // A folder added in Settings starts read-only on the Windows drive or in the user folder.
    {
        wchar_t windir[MAX_PATH]{};
        GetWindowsDirectoryW(windir, MAX_PATH);
        const fs::path system_root = fs::path(windir).root_path();
        CHECK(wsm::runtime::default_share_access(system_root / "Data") == DriveAccess::ReadOnly);
        CHECK(wsm::runtime::default_share_access(system_root) == DriveAccess::ReadOnly);
        CHECK(wsm::runtime::default_share_access(base) == DriveAccess::ReadOnly);   // temp is in the profile
        CHECK(wsm::runtime::share_needs_write_warning(system_root / "Data") && wsm::runtime::share_needs_write_warning(base));
        for (char letter : wsm::runtime::present_drive_letters()) {
            const fs::path other = fs::path(std::wstring(1, static_cast<wchar_t>(letter)) + L":\\") / "Shared";
            if (other.root_path() == system_root) continue;
            CHECK(wsm::runtime::default_share_access(other) == DriveAccess::ReadWrite);   // another drive's folder
            CHECK(!wsm::runtime::share_needs_write_warning(other));
            CHECK(wsm::runtime::share_needs_write_warning(other.root_path()));            // its whole drive
            break;
        }
    }

    fs::remove_all(base);
    std::cout << "wsmac_webdav_tests passed\n";
    return 0;
}
