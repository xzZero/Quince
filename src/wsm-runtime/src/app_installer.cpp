#include "wsm/app_installer.hpp"
#include "wsm/child_processes.hpp"
#include "wsm/guest_app_path.hpp"
#include "wsm/guest_ssh.hpp"
#include "wsm/paths.hpp"
#include "wsm/secret_file.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <thread>

namespace wsm::runtime {

namespace fs = std::filesystem;

namespace {

constexpr const char* kInbox = "Library/Caches/WSM/inbox";

std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool ends_with(const std::string& s, const std::string& suffix) {
    return s.size() > suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

// A file name that's safe on the remote command line; keeps compound extensions (.tar.gz).
std::string safe_remote_name(const std::string& name) {
    std::string o;
    for (char c : name) o += (std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_') ? c : '_';
    // The end (with the extension) fits guest_copy_to's 200-byte path next to the inbox prefix.
    if (o.size() > 150) o.erase(0, o.size() - 150);
    return o.empty() ? std::string("package") : o;
}

std::vector<std::string> split(const std::string& s, char d) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == d) { out.push_back(cur); cur.clear(); }
        else cur += c;
    }
    out.push_back(cur);
    return out;
}

std::string stem_of(const std::string& name) {
    const auto dot = name.find_last_of('.');
    return dot == std::string::npos || dot == 0 ? name : name.substr(0, dot);
}

// Opens a regular file without following a final symlink; -1 unless it is the same file (dev, ino)
// and not hard-linked (L-106).
// O_NONBLOCK: a FIFO swapped in after the check must not hang the worker (it is then refused).
int open_checked(const fs::path& p, uint64_t dev, uint64_t ino) {
    const int fd = ::open(p.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    struct stat st{};
    if (fd >= 0 && ::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_nlink == 1 && static_cast<uint64_t>(st.st_dev) == dev &&
        static_cast<uint64_t>(st.st_ino) == ino)
        return fd;
    if (fd >= 0) ::close(fd);
    return -1;
}

bool is_png(const fs::path& p) {
    static const char sig[8] = {'\x89', 'P', 'N', 'G', '\r', '\n', '\x1a', '\n'};
    char head[8] = {};
    std::ifstream in(p, std::ios::binary);
    return in.read(head, 8) && std::memcmp(head, sig, 8) == 0;
}

} // namespace

bool snapshot_tree(int dirfd, std::map<std::string, std::string>& out, const std::string& prefix) {
    const int dup = ::fcntl(dirfd, F_DUPFD_CLOEXEC, 3);   // fdopendir owns its fd
    DIR* d = dup >= 0 ? ::fdopendir(dup) : nullptr;
    if (!d) { if (dup >= 0) ::close(dup); return false; }
    ::rewinddir(d);
    bool ok = true;
    while (ok) {
        errno = 0;
        const dirent* e = ::readdir(d);
        if (!e) { ok = errno == 0; break; }
        const std::string n = e->d_name;
        if (n == "." || n == "..") continue;
        struct stat st{};
        if (::fstatat(::dirfd(d), n.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) { ok = false; break; }
        if (S_ISREG(st.st_mode) && st.st_nlink > 1) { ok = false; break; }
        out[prefix + n] = std::to_string(st.st_dev) + ":" + std::to_string(st.st_ino);
        if (S_ISDIR(st.st_mode)) {
            const int sub = ::openat(::dirfd(d), n.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            ok = sub >= 0 && snapshot_tree(sub, out, prefix + n + "/");
            if (sub >= 0) ::close(sub);
        }
    }
    ::closedir(d);
    return ok;
}

std::optional<InstallKind> install_kind_of(const fs::path& p) {
    const std::string n = lower(p.filename().string());
    for (const char* e : {".zip", ".tar", ".tar.gz", ".tgz", ".tar.bz2", ".tar.xz", ".xip"})
        if (ends_with(n, e)) return InstallKind::Archive;
    if (ends_with(n, ".dmg")) return InstallKind::Dmg;
    if (ends_with(n, ".pkg") || ends_with(n, ".mpkg")) return InstallKind::Pkg;
    if (ends_with(n, ".app")) return InstallKind::App;
    return std::nullopt;
}

std::variant<InstallSource, std::string> check_install_source(const std::string& path, bool chosen_by_user,
                                                              const std::vector<Share>& shares,
                                                              const std::vector<fs::path>& protected_paths) {
    // 1. Absolute, no NUL, resolvable. Every later check runs on the canonical path, so a symlink
    //    is judged by its target.
    if (path.empty() || path[0] != '/' || path.find('\0') != std::string::npos) return std::string("Give the full path of the file to install.");
    std::error_code ec;
    const fs::path canonical = fs::canonical(path, ec);
    if (ec) return std::string("That file couldn't be found. It may have been moved.");
    // 2. A known kind: a regular file, or a folder for .app.
    const auto kind = install_kind_of(canonical);
    struct stat st{};
    if (!kind || ::stat(canonical.c_str(), &st) != 0 || (*kind == InstallKind::App ? !S_ISDIR(st.st_mode) : !S_ISREG(st.st_mode)))
        return std::string("Quince installs .dmg, .pkg, .mpkg, .zip, .tar, .tar.gz, .tgz, .tar.bz2, .tar.xz and .xip files and .app folders.");
    // 3. Never a protected path (keys, secrets, the data root...), nor a .app folder holding one
    //    (tar would pack it).
    const auto holds = [&](const fs::path& p) { return *kind == InstallKind::App && path_is_protected(p, {canonical}); };
    if (path_is_protected(canonical, protected_paths) || std::any_of(protected_paths.begin(), protected_paths.end(), holds))
        return std::string("Quince doesn't read files from that folder.");
    // L-106: a hard link may be a protected file under another name: none as the source, nor (a
    // .app, which tar packs whole) anywhere inside it. A folder that can't be read through fails closed.
    bool linked = !S_ISDIR(st.st_mode) && st.st_nlink > 1;
    if (*kind == InstallKind::App) {
        for (fs::recursive_directory_iterator it(canonical, ec), end; !linked && !ec && it != end; it.increment(ec)) {
            struct stat e{};
            linked = ::lstat(it->path().c_str(), &e) != 0 || (!S_ISDIR(e.st_mode) && e.st_nlink > 1);
        }
        linked = linked || ec;
    }
    if (linked) return std::string("Quince doesn't install hard-linked files: one may be a protected file under another name.");
    // 4. Without the user's own pick, only a file in a shared folder.
    if (!chosen_by_user && share_guest_path(shares, canonical).empty())
        return std::string("That file isn't in a shared folder. Choose it in Quince to install it.");
    InstallSource src;
    src.canonical = canonical;
    src.kind = *kind;
    src.display_name = canonical.filename().string();
    src.remote_name = safe_remote_name(src.display_name) + (*kind == InstallKind::App ? ".tar" : "");
    src.dev = static_cast<uint64_t>(st.st_dev);
    src.ino = static_cast<uint64_t>(st.st_ino);
    return src;
}

AppInstaller::AppInstaller(std::string root, RuntimeHost& runtime, GuestLink& link, std::function<std::optional<GuestSsh>()> ssh,
                           AppRegistry& registry, std::mutex& registry_mu)
    : root_(std::move(root)), runtime_(runtime), link_(link), ssh_(std::move(ssh)), registry_(registry), registry_mu_(registry_mu) {}

AppInstaller::~AppInstaller() {
    if (worker_.joinable()) worker_.join();
}

uint64_t AppInstaller::begin(const std::string& file, bool open_after, bool xcode_license, bool ios_platform, bool user) {
    std::unique_lock<std::mutex> lk(mu_);
    // P8-021: a user's install outwaits the app sync's add (each is a few seconds), not another user's.
    if (user) idle_.wait_for(lk, user_wait, [&] { return !busy_.load() || user_job_; });
    if (busy_.exchange(true)) return 0;
    user_job_ = user;
    const uint64_t job = next_job_.fetch_add(1);
    st_ = InstallStatus{};
    st_.job = job;
    st_.running = true;
    st_.file = file;
    st_.stage = "Getting ready";
    st_.opens = open_after;
    st_.accept_xcode_license = xcode_license;
    st_.ios_platform = ios_platform;
    return job;
}

uint64_t AppInstaller::start(const InstallSource& src, bool open_after, bool accept_xcode_license, bool ios_platform) {
    const uint64_t job = begin(src.display_name, open_after, accept_xcode_license, ios_platform, true);
    if (!job) return 0;
    if (worker_.joinable()) worker_.join();
    worker_ = std::thread(&AppInstaller::run, this, src, std::string(), open_after, accept_xcode_license, ios_platform, true);
    return job;
}

uint64_t AppInstaller::start_builtin(const std::string& a, bool open_after, bool user) {
    if (!is_guest_app_path(a)) return 0;
    const uint64_t job = begin(guest_app_name(a), open_after, true, false, user);
    if (!job) return 0;
    if (worker_.joinable()) worker_.join();
    worker_ = std::thread(&AppInstaller::run, this, InstallSource{}, a, open_after, true, false, user);
    return job;
}

InstallStatus AppInstaller::status() const {
    std::lock_guard<std::mutex> lk(mu_);
    return st_;
}

std::string AppInstaller::status_json() const {
    const InstallStatus s = status();
    nlohmann::json apps = nlohmann::json::array();
    for (size_t i = 0; i < s.app_ids.size(); ++i) apps.push_back({{"id", s.app_ids[i]}, {"name", s.app_names[i]}});
    const nlohmann::json j = {{"job", s.job}, {"running", s.running}, {"done", s.done}, {"ok", s.ok}, {"percent", s.percent},
                              {"stage", s.stage}, {"error", s.error}, {"file", s.file}, {"opens", s.opens},
                              {"accept_xcode_license", s.accept_xcode_license}, {"ios_platform", s.ios_platform}, {"apps", apps}};
    // Names come from the guest or a file name: invalid UTF-8 is replaced, never thrown.
    return j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

void AppInstaller::set(int percent, const std::string& stage) {
    std::lock_guard<std::mutex> lk(mu_);
    st_.percent = percent;
    st_.stage = stage;
}

void AppInstaller::fail(const std::string& error) {
    std::lock_guard<std::mutex> lk(mu_);
    st_.running = false;
    st_.done = true;
    st_.ok = false;
    st_.error = error;
}

void AppInstaller::run(InstallSource src, std::string builtin, bool open_after, bool xcode_license, bool ios_platform, bool user) {
    struct Release {
        AppInstaller& i;
        ~Release() {
            { std::lock_guard<std::mutex> lk(i.mu_); i.busy_.store(false); }
            i.idle_.notify_all();
        }
    } release{*this};
    std::error_code ec;

    // 1. Runtime awake and the guest reachable.
    set(5, "Starting the macOS runtime");
    std::string err;
    if (!runtime_.ensure_running(err)) { fail("The macOS runtime couldn't start: " + err); return; }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(240);
    while (!link_.connected() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(500));
    const auto g = link_.connected() ? ssh_() : std::nullopt;
    if (!g) { fail("The macOS runtime didn't respond. Try again in a minute."); return; }

    {
        const int fd = ::open((wsm::core::asset_dir() / "guest" / "agent" / "wsm-install.sh").c_str(), O_RDONLY | O_CLOEXEC);
        const bool copied = fd >= 0 && guest_copy_to(*g, fd, "Library/Caches/WSM/wsm-install.sh", 60000);
        if (fd >= 0) ::close(fd);
        if (!copied) { fail("The installer couldn't be copied into the macOS runtime."); return; }
    }
    std::string install_cmd;
    if (!builtin.empty()) {
        // Ships with macOS: nothing to copy, the script only reports it (path vetted in start_builtin).
        set(45, "Adding " + guest_app_name(builtin));
        const std::string command = "zsh ~/Library/Caches/WSM/wsm-install.sh --builtin " +
                                    guest_shell_quote(builtin) + " ~/Library/Caches/WSM/icons";
        // Encoded, so Unicode app names arrive unchanged and shell metacharacters stay inside the quoted argument.
        install_cmd = "printf %s " + guest_command_base64(command) + " | base64 -D | zsh";
    } else {
        // 2. Copy in, from the checked file's fd. A .app folder is packed with tar first (L-104).
        set(20, "Copying " + src.display_name);
        fs::path pack;
        int fd = -1;
        if (src.kind == InstallKind::App) {
            const fs::path dir = fs::path(root_) / "cache" / "tmp" / "wsm-import";
            std::string hex;
            if (!wsm::core::ensure_private_dir(dir) || !wsm::core::random_hex(8, hex)) { fail("The app folder couldn't be packed for copying."); return; }
            pack = dir / ("wsm-pack-" + hex + ".tar");
            const int made = ::open(pack.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
            if (made >= 0) ::close(made);
            // L-104: tar packs the checked folder itself, held open here and handed over as its stdin
            // (-C /proc/self/fd/0), so a folder swapped in at that path after the check is never read.
            const int held = ::open(src.canonical.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            struct stat hst{};
            const bool same = held >= 0 && ::fstat(held, &hst) == 0 && static_cast<uint64_t>(hst.st_dev) == src.dev &&
                              static_cast<uint64_t>(hst.st_ino) == src.ino;
            if (!same) {
                if (held >= 0) ::close(held);
                fs::remove(pack, ec);
                fail("That folder changed after it was checked. Try again.");
                return;
            }
            // Members "./<name>/...", as packing by path made them; the name is escaped for tar's sed
            // replacement (\, & and the | delimiter); S: symlink targets stay as they are.
            const std::string name = src.canonical.filename().string();
            std::string esc;
            for (char c : name) esc += (c == '\\' || c == '&' || c == '|') ? std::string("\\") + c : std::string(1, c);
            std::map<std::string, std::string> before, after;
            const bool walked = snapshot_tree(held, before);
            SpawnOptions o;
            o.stdio = {held, -1, -1};
            const pid_t pid = made < 0 || !walked || name.find('\n') != std::string::npos
                                  ? -1
                                  : spawn_owned({"/usr/bin/tar", "-cf", pack.string(), "-C", "/proc/self/fd/0",
                                                 "--transform", "s|^\\.|./" + esc + "|S", "."}, o);
            const auto rc = pid < 0 ? std::nullopt : wait_owned(pid, kInstallCopyTimeout);   // L-112: as long as the copy may take
            if (pid >= 0 && !rc) kill_owned(pid, std::chrono::milliseconds(200));
            struct stat st{};
            // L-104: re-walk the held folder; a hard link or a swapped entry since the first walk voids the pack.
            const bool stable = walked && rc == 0 && snapshot_tree(held, after) && after == before;
            ::close(held);
            if (rc == 0 && !stable) { fs::remove(pack, ec); fail("That folder changed while it was packed, or holds a hard link. Try again."); return; }
            if (rc == 0 && ::stat(pack.c_str(), &st) == 0) fd = open_checked(pack, static_cast<uint64_t>(st.st_dev), static_cast<uint64_t>(st.st_ino));
            if (fd < 0) { fs::remove(pack, ec); fail("The app folder couldn't be packed for copying."); return; }
        } else {
            fd = open_checked(src.canonical, src.dev, src.ino);
            if (fd < 0) { fail("That file changed after it was checked. Try again."); return; }
        }
        const bool copied = guest_copy_to(*g, fd, std::string(kInbox) + "/" + src.remote_name, static_cast<uint32_t>(kInstallCopyTimeout.count()));
        ::close(fd);
        if (!pack.empty()) fs::remove(pack, ec);
        if (!copied) { fail("The file couldn't be copied into the macOS runtime."); return; }

        // 3. Install inside macOS.
        set(45, "Installing");
        // P4 X1: the Xcode licence consent travels as environment (wsm-install.sh's xcode_first_launch).
        const std::string consent = std::string(xcode_license ? "WSM_XCODE_LICENSE=accept " : "") +
                                    (xcode_license && ios_platform ? "WSM_XCODE_IOS=1 " : "");
        const std::string inbox = std::string("~/") + kInbox + "/" + src.remote_name;
        install_cmd = consent + "zsh ~/Library/Caches/WSM/wsm-install.sh " + inbox + " ~/Library/Caches/WSM/icons; "
                      "rc=$?; rm -f " + inbox + "; exit $rc";
    }
    struct Found { std::string id, name, ver, app, png; };
    std::vector<Found> found;
    std::string last_error;
    const int rc = guest_exec_lines(*g, install_cmd, 120 * 60 * 1000,   // Xcode: unpacking a .xip and its first-launch setup
        [&](const std::string& line) {
            if (line.rfind("STAGE ", 0) == 0) set(60, line.substr(6));
            else if (line.rfind("ERROR ", 0) == 0) last_error = line.substr(6);
            else if (line.rfind("APP ", 0) == 0) {
                auto f = split(line.substr(4), '\t');
                if (f.size() < 5) return;
                // The id becomes a file name: anything but a valid bundle id is dropped here.
                if (!valid_bundle_id(f[0])) { std::cerr << "[apps] skipped an APP line with an invalid bundle id\n"; return; }
                // L2: a builtin run adds only the app it was started for, whatever else the guest prints.
                if (!builtin.empty() && f[3] != builtin) { std::cerr << "[apps] skipped an APP line the builtin run did not ask for\n"; return; }
                found.push_back({f[0], f[1], f[2], f[3], f[4]});
            }
        });
    const std::string what = builtin.empty() ? stem_of(src.display_name) : guest_app_name(builtin);
    if (rc != 0 || found.empty()) {
        const std::string why = last_error.empty() ? "the installer stopped unexpectedly" : last_error;
        fail(std::string(builtin.empty() ? "Couldn't install " : "Couldn't add ") + what + ": " + why + ".");
        return;
    }

    // 4. Icons and the library. Name, version and path are the guest's text, stored as given.
    set(85, "Adding to the library");
    fs::create_directories(fs::path(root_) / "runtime" / "apps" / "icons", ec);
    std::vector<std::string> ids, names;
    // L2: hidden-apps.txt (removed apps) is read under registry_mu_, the lock /api/apps/remove writes it under (L-105).
    // A guest-driven run (the app sync) never brings back a hidden app; an explicit user action unhides it.
    const fs::path hidden_file = fs::path(root_) / "runtime" / "config" / "hidden-apps.txt";
    const auto hidden_lines = [&] {
        std::vector<std::string> v;
        std::ifstream in(hidden_file);
        for (std::string l; std::getline(in, l);) if (!l.empty()) v.push_back(l);
        return v;
    };
    const auto hidden_listed = [&](const std::string& id) { const auto v = hidden_lines(); return std::find(v.begin(), v.end(), id) != v.end(); };
    const auto unhide = [&](const std::string& id) {
        std::string text;
        for (const auto& l : hidden_lines()) if (l != id) text += l + "\n";
        wsm::core::write_secret_file(hidden_file, text);
    };
    for (const auto& a : found) {
        if (!user) { std::lock_guard<std::mutex> lk(registry_mu_); if (hidden_listed(a.id)) continue; }   // before the icon is copied
        const std::string png = app_icon_file(root_, a.id, ".png");
        // Checked before it replaces the icon, so a non-PNG never sits at the served path.
        const std::string fresh = png + ".new";
        if (guest_copy_from(*g, a.png, fresh, 8ull << 20, 60000) && is_png(fresh)) fs::rename(fresh, png, ec);
        fs::remove(fresh, ec);
        AppBundleInfo info;
        info.id = a.id;
        info.name = a.name;
        info.version = a.ver;
        info.bundle_path = a.app;                         // path inside the runtime
        info.executable_path = a.app;
        info.icon_path = fs::exists(png, ec) ? png : std::string();
        info.arch = BinaryArch::Universal;
        {
            std::lock_guard<std::mutex> lk(registry_mu_);
            if (hidden_listed(a.id)) {
                if (!user) { fs::remove(png, ec); continue; }   // raced with a removal: leave nothing behind
                unhide(a.id);
            }
            registry_.upsert(info);
            registry_.save();
        }
        ids.push_back(a.id);
        names.push_back(a.name);
    }
    if (ids.empty()) { fail(std::string(builtin.empty() ? "Couldn't install " : "Couldn't add ") + what + ": it was removed from the library."); return; }
    {
        std::lock_guard<std::mutex> lk(mu_);
        st_.app_ids = ids;
        st_.app_names = names;
    }

    // 5. Launchers and opening are P3's (on_installed).
    if (on_installed) on_installed(ids, open_after);
    std::lock_guard<std::mutex> lk(mu_);
    st_.percent = 100;
    st_.stage = names.size() == 1 ? (names.front() + (builtin.empty() ? " is installed" : " is ready")) : (std::to_string(names.size()) + " apps installed");
    st_.running = false;
    st_.done = true;
    st_.ok = true;
}

const char* const kAppScanCommand =
    "(setopt null_glob; for a in /Applications/*.app /Applications/*/*.app; do [ -L \"$a\" ] && continue; "
    "i=$(defaults read \"$a/Contents/Info\" CFBundleIdentifier 2>/dev/null) && echo \"APP|$i|$a\"; "
    "done) 2>/dev/null; true";

AppSyncPlan plan_app_sync(const std::string& scan_out, const std::set<std::string>& hidden) {
    AppSyncPlan p;
    std::vector<std::pair<std::string, std::string>> scanned;
    std::set<std::string> present;
    std::istringstream lines(scan_out);
    for (std::string l; std::getline(lines, l);) {
        if (!l.empty() && l.back() == '\r') l.pop_back();
        if (l.rfind("APP|", 0) != 0) continue;
        const size_t bar = l.find('|', 4);
        if (bar == std::string::npos) continue;
        std::string id = l.substr(4, bar - 4);
        present.insert(id);
        scanned.emplace_back(std::move(id), l.substr(bar + 1));
    }
    for (const auto& h : hidden)
        if (h.rfind("com.apple.", 0) == 0 || present.count(h)) p.hidden.insert(h);
    p.hidden_changed = p.hidden.size() != hidden.size();
    std::vector<std::pair<std::string, std::string>> all = {{"com.apple.Safari", "/Applications/Safari.app"},
                                                            {"com.apple.AppStore", "/System/Applications/App Store.app"}};
    all.insert(all.end(), scanned.begin(), scanned.end());
    all.insert(all.end(), {{"com.apple.finder", "/System/Library/CoreServices/Finder.app"},
                           {"com.apple.systempreferences", "/System/Applications/System Settings.app"},
                           {"com.apple.Console", "/System/Applications/Utilities/Console.app"},
                           {"com.apple.DiskUtility", "/System/Applications/Utilities/Disk Utility.app"}});
    for (auto& a : all)
        if (valid_bundle_id(a.first) && is_guest_app_path(a.second) && !p.hidden.count(a.first)) p.add.push_back(std::move(a));
    return p;
}

bool app_sync_start_next(const AppSyncPlan& plan, AppRegistry& registry, std::mutex& registry_mu, const fs::path& hidden_file,
                         const std::function<uint64_t(const std::string&)>& start) {
    std::lock_guard<std::mutex> lk(registry_mu);   // L-105: /api/apps/remove takes an app off and hides it under it
    std::set<std::string> hidden;
    std::ifstream in(hidden_file);
    for (std::string l; std::getline(in, l);) if (!l.empty()) hidden.insert(l);
    for (const auto& [id, path] : plan.add) {
        AppBundleInfo known;
        if (!hidden.count(id) && !registry.find(id, known) && start(path)) return true;
    }
    return false;
}

} // namespace wsm::runtime
