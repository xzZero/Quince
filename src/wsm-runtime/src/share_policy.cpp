#include "wsm/share_policy.hpp"
#include "wsm/api_token.hpp"
#include "wsm/paths.hpp"
#include "wsm/product.hpp"
#include "wsm/runtime_storage.hpp"
#include "wsm/storage_move.hpp"
#include "wsm/vm_paths.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <mutex>
#include <set>

namespace wsm::runtime {

const char* drive_access_name(DriveAccess a) {
    switch (a) {
        case DriveAccess::Off: return "off";
        case DriveAccess::ReadOnly: return "ro";
        case DriveAccess::ReadWrite: return "rw";
    }
    return "off";
}

bool parse_drive_access(const std::string& name, DriveAccess& out) {
    if (name == "off") out = DriveAccess::Off;
    else if (name == "ro") out = DriveAccess::ReadOnly;
    else if (name == "rw") out = DriveAccess::ReadWrite;
    else return false;
    return true;
}

namespace {

namespace fs = std::filesystem;

// Share names as macOS (case-insensitive APFS) compares them: ASCII without case.
bool equal_no_case(const std::string& a, const std::string& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](unsigned char x, unsigned char y) {
               return std::tolower(x) == std::tolower(y);
           });
}

fs::path shares_file(const fs::path& root) { return root / "runtime" / "config" / "shares"; }

// path equals base or lies under it, by component (both already canonical).
bool same_or_under(const fs::path& path, const fs::path& base) {
    if (base.empty()) return false;
    auto b = base.begin(), p = path.begin();
    for (; b != base.end(); ++b, ++p) {
        if (b->empty()) continue;   // a trailing separator
        if (p == path.end() || *p != *b) return false;
    }
    return true;
}

fs::path weak(const fs::path& p) {
    std::error_code ec;
    fs::path w = fs::weakly_canonical(p, ec);
    return ec ? fs::path() : w;
}

// One stderr line per dropped share path, not one per WebDAV request.
void log_dropped(const fs::path& p) {
    static std::mutex mu;
    static std::set<std::string> seen;
    std::lock_guard<std::mutex> lk(mu);
    if (seen.insert(p.string()).second) std::cerr << "[share] not shared any more (not a valid folder): " << p.string() << "\n";
}

} // namespace

fs::path default_share_folder(const fs::path&) { return wsm::core::home_dir() / wsm::product::kShareName; }

std::optional<fs::path> canonical_share_root(const fs::path& p) {
    std::error_code ec;
    fs::path c = fs::canonical(p, ec);
    if (ec || !fs::is_directory(c, ec)) return std::nullopt;
    return c;
}

bool path_is_protected(const fs::path& canonical, const std::vector<fs::path>& protected_paths) {
    return std::any_of(protected_paths.begin(), protected_paths.end(), [&](const fs::path& p) { return same_or_under(canonical, p); });
}

bool valid_share_path(const fs::path& path) {
    const auto c = canonical_share_root(path);
    if (!c || *c == "/") return false;
    for (const char* sys : {"/proc", "/sys", "/dev", "/run"})
        if (same_or_under(*c, sys)) return false;
    const fs::path assets = wsm::core::asset_dir();
    return !path_is_protected(*c, share_protected_paths(wsm::core::resolve_wsm_root(), wsm::core::exe_dir(), assets));
}

bool is_drive_root(const fs::path& path) {
    std::error_code ec;
    return fs::canonical(path, ec) == "/" && !ec;
}

std::vector<ShareEntry> load_shares(const fs::path& root) {
    std::vector<ShareEntry> out;
    if (std::ifstream in(shares_file(root), std::ios::binary); in) {
        for (std::string line; std::getline(in, line);) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const size_t tab = line.find('\t');
            DriveAccess a = DriveAccess::Off;
            if (tab == std::string::npos || !parse_drive_access(line.substr(0, tab), a)) continue;
            const size_t tab2 = line.find('\t', tab + 1);
            const fs::path p = line.substr(tab + 1, tab2 == std::string::npos ? std::string::npos : tab2 - tab - 1);
            const std::string name = tab2 == std::string::npos ? std::string() : line.substr(tab2 + 1);
            if (!p.is_absolute()) continue;
            // A folder that is not there (yet) stays listed; effective_shares leaves it out.
            std::error_code ec;
            if (fs::symlink_status(p, ec).type() != fs::file_type::not_found && !valid_share_path(p)) {
                log_dropped(p);
                continue;
            }
            out.push_back({p, a, name});
        }
        assign_share_names(out);
        return out;
    }
    out.push_back({default_share_folder(root), DriveAccess::ReadWrite});
    assign_share_names(out);
    return out;
}

bool save_shares(const fs::path& root, const std::vector<ShareEntry>& given, std::string& err) {
    // A share that was already there keeps the name macOS knows it by.
    std::vector<ShareEntry> entries = given;
    const auto before = load_shares(root);
    for (auto& e : entries) {
        if (!e.name.empty()) continue;
        for (const auto& b : before)
            if (b.path.lexically_normal() == e.path.lexically_normal()) e.name = b.name;
    }
    assign_share_names(entries);
    const fs::path file = shares_file(root);
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    for (const auto& e : entries) out << drive_access_name(e.access) << '\t' << e.path.string() << '\t' << e.name << '\n';
    out.close();
    if (!out) { err = "Couldn't save the shared folders."; return false; }
    return true;
}

namespace {
fs::path share_root_of(const fs::path& path) {
    fs::path root = path.lexically_normal();
    if (!root.has_filename() && root.has_relative_path()) root = root.parent_path();   // "x/" -> "x"
    return root;
}
} // namespace

void assign_share_names(std::vector<ShareEntry>& entries) {
    std::vector<std::string> taken;
    const auto is_taken = [&](const std::string& name) {
        return std::any_of(taken.begin(), taken.end(), [&](const std::string& t) { return equal_no_case(t, name); });
    };
    // Saved names first, so a new entry never takes one; a broken or duplicate one is renamed.
    for (auto& e : entries) {
        if (e.name.empty()) continue;
        if (!safe_path_segment(e.name) || e.name.find_first_of("/\\:*?\"<>|") != std::string::npos || is_taken(e.name)) e.name.clear();
        else taken.push_back(e.name);
    }
    for (auto& e : entries) {
        if (!e.name.empty()) continue;
        std::string base = share_root_of(e.path).filename().string();
        if (!safe_path_segment(base) || base.find_first_of("/\\:*?\"<>|") != std::string::npos) base = "Share";
        std::string name = base;
        for (int n = 2; is_taken(name); ++n) name = base + "-" + std::to_string(n);
        e.name = name;
        taken.push_back(name);
    }
}

std::vector<Share> effective_shares(const std::vector<ShareEntry>& given) {
    std::vector<ShareEntry> entries = given;
    assign_share_names(entries);   // a no-op for a loaded list
    std::vector<Share> out;
    for (const auto& e : entries) {
        if (e.access == DriveAccess::Off) continue;
        const auto root = canonical_share_root(e.path);
        if (!root) continue;   // missing
        if (!valid_share_path(*root)) { log_dropped(e.path); continue; }
        out.push_back({e.name, *root, e.access});
    }
    return out;
}

bool safe_path_segment(std::string_view segment) {
    while (!segment.empty() && (segment.back() == '.' || segment.back() == ' ')) segment.remove_suffix(1);
    if (segment.empty()) return false;
    // Win32 maps a device name to the device whatever the extension ("nul.txt", "aux .log").
    std::string base(segment.substr(0, segment.find('.')));
    while (!base.empty() && base.back() == ' ') base.pop_back();
    for (char& c : base) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (base == "CON" || base == "PRN" || base == "AUX" || base == "NUL") return false;
    if (base.size() == 4 && (base.rfind("COM", 0) == 0 || base.rfind("LPT", 0) == 0) && base[3] >= '1' && base[3] <= '9') return false;
    return true;
}

std::string share_guest_path(const std::vector<Share>& shares, const fs::path& host_path) {
    const fs::path p = host_path.lexically_normal();
    const Share* best = nullptr;
    fs::path best_root;
    for (const auto& s : shares) {
        const fs::path r = share_root_of(s.root);
        if (!same_or_under(p, r)) continue;
        if (!best || r.native().size() > best_root.native().size()) { best = &s; best_root = r; }   // nested shares: the deepest wins
    }
    if (!best) return {};
    fs::path rest = p.lexically_relative(best_root);
    std::string r = rest == "." ? std::string() : rest.string();
    while (!r.empty() && r.back() == '/') r.pop_back();
    return "$HOME/Windows/" + best->name + (r.empty() ? "" : "/" + r);
}

std::vector<fs::path> share_protected_paths(const fs::path& root, const fs::path& bin_dir, const fs::path& ui_dir) {
    std::vector<fs::path> in;
    const auto add = [&](const fs::path& p) { if (p.is_absolute()) in.push_back(p); };
    if (!root.empty()) {
        // The runtime folders may be symlinks to the storage target; their canonical paths cover it.
        for (const auto& p : {root, root / "runtime" / "reims-ctl" / "vms", root / "runtime" / "reims-ctl" / "installers",
                              root / "cache" / "tmp", runtime_storage_path(root)})
            add(p);
        // The folders of the daemon's 0600 secrets, listed so a moved file stays covered: the API,
        // share and interop tokens, the runtime password and the guest ssh key.
        add(wsm::core::api_token_path(root.string()).parent_path());
        add(root / "runtime" / "config");
        // A storage move's old and new copies (the old one is no longer behind the links).
        for (const auto& p : move_protected_paths(root)) add(p);
        if (const auto vm = vm_paths(root, default_instance(root))) add(vm->guest_dir());
    }
    add(bin_dir);
    add(ui_dir);
    if (const fs::path home = wsm::core::home_dir(); !home.empty()) {
        add(home / ".ssh");
        add(home / ".gnupg");
        // Git's global config can name a credential helper, core.fsmonitor or core.sshCommand:
        // host code execution (security review L2).
        add(home / ".gitconfig");
        // Autostart and exec vectors, as WSMac protected Startup, Start menu and profiles: what a
        // login, a session or a shell runs.
        for (const char* d : {".config/git", ".config/autostart", ".config/systemd/user", ".config/systemd/user.control",
                              ".config/environment.d", ".config/plasma-workspace/env", ".config/plasma-workspace/shutdown",
                              ".config/autostart-scripts", ".config/fish", ".local/share/applications",
                              ".local/share/systemd/user", ".local/share/dbus-1/services", ".local/share/flatpak/exports",
                              ".local/share/flatpak/overrides", ".local/bin"})
            add(home / d);
        for (const char* f : {".bashrc", ".bash_profile", ".bash_login", ".bash_logout", ".profile", ".pam_environment",
                              ".xprofile", ".xsessionrc", ".xinitrc", ".xsession"})
            add(home / f);
    }
    // zsh's rc files: in $HOME (where ~/.zshenv often sets ZDOTDIR) and in $ZDOTDIR.
    for (const fs::path& zdot : {wsm::core::home_dir(), fs::path(std::getenv("ZDOTDIR") ? std::getenv("ZDOTDIR") : "")})
        for (const char* f : {".zshrc", ".zprofile", ".zshenv", ".zlogin", ".zlogout"}) add(zdot / f);
    if (const fs::path cfg = wsm::core::xdg_dir("XDG_CONFIG_HOME", ".config"); !cfg.empty()) {
        add(cfg / wsm::product::kDataDirName);
        for (const char* d : {"git", "autostart", "systemd/user", "systemd/user.control", "environment.d",
                              "plasma-workspace/env", "plasma-workspace/shutdown", "autostart-scripts", "fish"})
            add(cfg / d);
    }
    if (const fs::path data = wsm::core::xdg_dir("XDG_DATA_HOME", ".local/share"); !data.empty()) {
        add(data / "applications");
        add(data / "flatpak" / "exports");   // its share/applications is on XDG_DATA_DIRS
        add(data / "flatpak" / "overrides");
        add(data / "systemd" / "user");        // user units, as in ~/.config/systemd/user
        add(data / "dbus-1" / "services");     // D-Bus activates these on demand
    }
    if (const char* run = std::getenv("XDG_RUNTIME_DIR")) add(fs::path(run) / wsm::product::kDataDirName);
    // A path not made yet stays protected (weakly_canonical): the guest must not create ~/.ssh.
    std::vector<fs::path> out;
    for (const auto& p : in)
        if (fs::path w = weak(p); !w.empty() && std::find(out.begin(), out.end(), w) == out.end()) out.push_back(w);
    return out;
}

std::optional<std::string> share_final_path(const fs::path& path) {
    const fs::path w = weak(path);
    if (w.empty()) return std::nullopt;
    return w.string();
}

std::optional<std::string> handle_final_path(int fd) {
    const std::string link = "/proc/self/fd/" + std::to_string(fd);
    std::string buf(4096, '\0');
    const ssize_t n = readlink(link.c_str(), buf.data(), buf.size());
    if (n <= 0 || static_cast<size_t>(n) >= buf.size() || buf[0] != '/') return std::nullopt;
    buf.resize(static_cast<size_t>(n));
    return buf;
}

bool share_final_allowed(const std::string& final_path, const fs::path& share_root, ShareUse use,
                         const std::vector<fs::path>& protected_paths) {
    const auto r = canonical_share_root(share_root);
    const fs::path f(final_path);
    if (!r || !same_or_under(f, *r)) return false;   // a symlink left the share
    for (const auto& p : protected_paths) {
        if (same_or_under(f, p)) return false;
        if (use != ShareUse::Entry && same_or_under(p, f)) return false;
    }
    return true;
}

bool share_path_allowed(const std::string& path, const fs::path& share_root, ShareUse use,
                        const std::vector<fs::path>& protected_paths) {
    const auto f = share_final_path(path);
    if (!f || !share_final_allowed(*f, share_root, use, protected_paths)) return false;
    if (use != ShareUse::CopySource) return true;
    // A recursive copy follows symlinks: none may lie below the source.
    std::error_code ec;
    if (fs::is_symlink(path, ec)) return false;
    if (!fs::is_directory(path, ec)) return !ec;
    for (auto it = fs::recursive_directory_iterator(path, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
        if (it->is_symlink(ec)) return false;
    return !ec;
}

bool share_needs_write_warning(const fs::path& path) {
    const fs::path c = weak(path);
    const fs::path home = weak(wsm::core::home_dir());
    if (c.empty() || home.empty() || c == home || !same_or_under(c, home)) return true;
    // A dotfile subtree of $HOME (~/.config, ~/.local...): settings and autostart live there.
    const fs::path first = *c.lexically_relative(home).begin();
    return first.string().rfind(".", 0) == 0;
}

DriveAccess default_share_access(const fs::path& path) {
    const fs::path c = weak(path);
    return !c.empty() && c == weak(default_share_folder({})) ? DriveAccess::ReadWrite : DriveAccess::ReadOnly;
}

} // namespace wsm::runtime
