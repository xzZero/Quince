#include "wsm/share_policy.hpp"
#include "wsm/storage_move.hpp"
#include "wsm/product.hpp"
#include "wsm/runtime_storage.hpp"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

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

std::string utf8_of(const fs::path& p) {
    const auto u = p.u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

fs::path path_of_utf8(const std::string& s) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

bool equal_no_case(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

fs::path shares_file(const fs::path& root) { return root / "runtime" / "config" / "shares"; }

} // namespace

fs::path default_share_folder(const fs::path& root) {
    const UINT h = GetDriveTypeW(L"H:\\");
    if (h == DRIVE_FIXED || h == DRIVE_REMOVABLE) return fs::path(L"H:\\WSMac-share");
    return root.root_path() / "WSMac-share";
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
            const fs::path p = path_of_utf8(line.substr(tab + 1, tab2 == std::string::npos ? std::string::npos : tab2 - tab - 1));
            const std::string name = tab2 == std::string::npos ? std::string() : line.substr(tab2 + 1);
            if (valid_share_path(p)) out.push_back({p, a, name});
        }
        assign_share_names(out);
        return out;
    }
    // First start with this policy: the shared folder, plus what the user had explicitly turned
    // on drive by drive. The old default (every drive but C: read-only) is not carried over.
    out.push_back({default_share_folder(root), DriveAccess::ReadWrite});
    std::ifstream old(root / "runtime" / "config" / "shared-drives");
    for (std::string line; std::getline(old, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::istringstream ls(line);
        std::string letter, access, rest;
        DriveAccess a = DriveAccess::Off;
        if (!(ls >> letter >> access) || (ls >> rest) || letter.size() != 1 || letter[0] < 'A' || letter[0] > 'Z' ||
            !parse_drive_access(access, a) || a == DriveAccess::Off)
            continue;
        out.push_back({fs::path(letter + ":\\"), a});
    }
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
            if (equal_no_case(b.path.lexically_normal().wstring(), e.path.lexically_normal().wstring())) e.name = b.name;
    }
    assign_share_names(entries);
    const fs::path file = shares_file(root);
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    for (const auto& e : entries) out << drive_access_name(e.access) << '\t' << utf8_of(e.path) << '\t' << e.name << '\n';
    out.close();
    if (!out) { err = "Couldn't save the shared folders."; return false; }
    return true;
}

bool valid_share_path(const fs::path& path) {
    const std::wstring name = path.root_name().wstring();
    return name.size() == 2 && name[1] == L':' && ((name[0] >= L'A' && name[0] <= L'Z') || (name[0] >= L'a' && name[0] <= L'z')) &&
           path.has_root_directory();
}

bool is_drive_root(const fs::path& path) {
    return valid_share_path(path) && !path.lexically_normal().has_relative_path();
}

namespace {
fs::path share_root_of(const fs::path& path) {
    fs::path root = path.lexically_normal();
    if (!root.has_filename() && root.has_relative_path()) root = root.parent_path();   // "X\" -> "X"
    return root;
}
} // namespace

void assign_share_names(std::vector<ShareEntry>& entries) {
    std::vector<std::wstring> taken;
    const auto is_taken = [&](const std::string& name) {
        const std::wstring w = path_of_utf8(name).wstring();
        return std::any_of(taken.begin(), taken.end(), [&](const std::wstring& t) { return equal_no_case(t, w); });
    };
    // Saved names first, so a new entry never takes one; a broken or duplicate one is renamed.
    for (auto& e : entries) {
        if (e.name.empty()) continue;
        if (!safe_path_segment(e.name) || e.name.find_first_of("/\\:*?\"<>|") != std::string::npos || is_taken(e.name)) e.name.clear();
        else taken.push_back(path_of_utf8(e.name).wstring());
    }
    for (auto& e : entries) {
        if (!e.name.empty() || !valid_share_path(e.path)) continue;
        const fs::path root = share_root_of(e.path);
        std::string base = is_drive_root(root)
            ? std::string(1, static_cast<char>(std::toupper(static_cast<unsigned char>(utf8_of(root.root_name())[0]))))
            : utf8_of(root.filename());
        if (!safe_path_segment(base)) base = "Share";
        std::string name = base;
        for (int n = 2; is_taken(name); ++n) name = base + "-" + std::to_string(n);
        e.name = name;
        taken.push_back(path_of_utf8(name).wstring());
    }
}

std::vector<Share> effective_shares(const std::vector<ShareEntry>& given) {
    std::vector<ShareEntry> entries = given;
    assign_share_names(entries);   // a no-op for a loaded list
    std::vector<Share> out;
    for (const auto& e : entries) {
        std::error_code ec;
        if (e.access == DriveAccess::Off || !valid_share_path(e.path) || !fs::is_directory(e.path, ec)) continue;
        out.push_back({e.name, share_root_of(e.path), e.access});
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

std::string share_guest_path(const std::vector<Share>& shares, const fs::path& windows_path) {
    const std::wstring p = windows_path.lexically_normal().wstring();
    const Share* best = nullptr;
    std::wstring best_root;
    for (const auto& s : shares) {
        std::wstring r = s.root.lexically_normal().wstring();
        while (r.size() > 3 && r.back() == L'\\') r.pop_back();
        if (p.size() < r.size() || !equal_no_case(p.substr(0, r.size()), r)) continue;
        if (p.size() > r.size() && r.back() != L'\\' && p[r.size()] != L'\\') continue;   // "C:\share2" is not in "C:\share"
        if (!best || r.size() > best_root.size()) { best = &s; best_root = r; }   // nested shares: the deepest wins
    }
    if (!best) return {};
    std::wstring rest = p.substr(best_root.size());
    while (!rest.empty() && rest.front() == L'\\') rest.erase(0, 1);
    while (!rest.empty() && rest.back() == L'\\') rest.pop_back();
    for (auto& c : rest) if (c == L'\\') c = L'/';
    return "$HOME/Windows/" + best->name + (rest.empty() ? "" : "/" + utf8_of(fs::path(rest)));
}

std::vector<char> present_drive_letters() {
    std::vector<char> letters;
    const DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if (!(mask & (1u << i))) continue;
        const wchar_t root[4] = {static_cast<wchar_t>(L'A' + i), L':', L'\\', 0};
        const UINT type = GetDriveTypeW(root);
        if (type == DRIVE_FIXED || type == DRIVE_REMOVABLE) letters.push_back(static_cast<char>('A' + i));
    }
    return letters;
}

namespace {

// "\\?\C:\x\" -> "C:\x"; empty for a UNC path or a volume without a drive letter.
std::wstring strip_final_prefix(std::wstring p) {
    if (p.rfind(L"\\\\?\\UNC\\", 0) == 0) return {};
    if (p.rfind(L"\\\\?\\", 0) == 0) p.erase(0, 4);
    if (p.size() < 3 || p[1] != L':' || p[2] != L'\\') return {};
    while (p.size() > 3 && p.back() == L'\\') p.pop_back();
    return p;
}

// Case-insensitive, as NTFS compares names.
bool same_or_under(const std::wstring& path, const std::wstring& base) {
    if (base.empty() || path.size() < base.size()) return false;
    if (CompareStringOrdinal(path.data(), static_cast<int>(base.size()), base.data(), static_cast<int>(base.size()), TRUE) != CSTR_EQUAL)
        return false;
    return path.size() == base.size() || base.back() == L'\\' || path[base.size()] == L'\\';
}

// Any reparse point (junction, symlink, mount point) at or below dir; true when unsure.
bool tree_has_reparse_point(const std::filesystem::path& dir) {
    const DWORD self = GetFileAttributesW(dir.c_str());
    if (self == INVALID_FILE_ATTRIBUTES) return true;
    if (self & FILE_ATTRIBUTE_REPARSE_POINT) return true;
    if (!(self & FILE_ATTRIBUTE_DIRECTORY)) return false;
    std::error_code ec;
    for (auto it = std::filesystem::recursive_directory_iterator(dir, ec); !ec && it != std::filesystem::recursive_directory_iterator();
         it.increment(ec)) {
        const DWORD a = GetFileAttributesW(it->path().c_str());
        if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_REPARSE_POINT)) return true;
    }
    return static_cast<bool>(ec);
}

std::filesystem::path known_folder(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::filesystem::path out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p) out = p;
    CoTaskMemFree(p);
    return out;
}

} // namespace

std::optional<std::wstring> share_final_path(const std::filesystem::path& path) {
    std::vector<std::wstring> missing;   // components below the deepest existing ancestor
    std::filesystem::path cur = path;
    for (;;) {
        HANDLE h = CreateFileW(cur.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            std::wstring buf(32768, L'\0');
            const DWORD n = GetFinalPathNameByHandleW(h, buf.data(), static_cast<DWORD>(buf.size()),
                                                      FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
            CloseHandle(h);
            if (!n || n >= buf.size()) return std::nullopt;
            buf.resize(n);
            std::wstring f = strip_final_prefix(buf);
            if (f.empty()) return std::nullopt;
            for (auto it = missing.rbegin(); it != missing.rend(); ++it) {
                if (f.back() != L'\\') f += L'\\';
                f += *it;
            }
            return f;
        }
        const DWORD err = GetLastError();
        if ((err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) || !cur.has_relative_path()) return std::nullopt;
        // Win32 drops trailing dots and spaces when it creates a name, so compare without them.
        std::wstring name = cur.filename().wstring();
        while (!name.empty() && (name.back() == L'.' || name.back() == L' ')) name.pop_back();
        if (name.empty()) return std::nullopt;
        missing.push_back(name);
        cur = cur.parent_path();
    }
}

std::optional<std::wstring> handle_final_path(void* handle) {
    std::wstring buf(32768, L'\0');
    const DWORD n = GetFinalPathNameByHandleW(static_cast<HANDLE>(handle), buf.data(), static_cast<DWORD>(buf.size()),
                                              FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!n || n >= buf.size()) return std::nullopt;
    buf.resize(n);
    std::wstring f = strip_final_prefix(buf);
    if (f.empty()) return std::nullopt;
    return f;
}

bool share_path_allowed(const std::filesystem::path& path, const std::filesystem::path& drive_root, ShareUse use,
                        const std::vector<std::filesystem::path>& protected_paths) {
    const auto f = share_final_path(path);
    if (!f || !share_final_allowed(*f, drive_root, use == ShareUse::CopySource ? ShareUse::Tree : use, protected_paths)) return false;
    return use != ShareUse::CopySource || !tree_has_reparse_point(path);
}

bool share_final_allowed(const std::wstring& final_path, const std::filesystem::path& drive_root, ShareUse use,
                         const std::vector<std::filesystem::path>& protected_paths) {
    const std::optional<std::wstring> f = final_path;
    const auto r = share_final_path(drive_root);
    if (!r || !same_or_under(*f, *r)) return false;   // a junction or symlink left the share
    for (const auto& p : protected_paths) {
        // A network path (a redirected Startup folder) is never inside a local share; skip it
        // without touching the network.
        if (p.native().rfind(L"\\\\", 0) == 0) continue;
        const auto e = share_final_path(p);
        if (!e) {
            // On a drive that is not there (an unplugged runtime storage drive): no share reaches it.
            if (GetDriveTypeW(p.root_path().c_str()) == DRIVE_NO_ROOT_DIR) continue;
            return false;   // cannot tell where it is: deny rather than guess
        }
        if (same_or_under(*f, *e)) return false;
        if (use != ShareUse::Entry && same_or_under(*e, *f)) return false;
    }
    // Shortcuts on the Desktops start programs: no .lnk there is read or written, and neither
    // Desktop is deleted or moved as a whole (review item 4).
    for (const auto& id : {FOLDERID_Desktop, FOLDERID_PublicDesktop}) {
        const auto desktop_path = known_folder(id);
        if (desktop_path.empty()) continue;
        const auto desktop = share_final_path(desktop_path);
        if (!desktop) return false;
        if (use != ShareUse::Entry && same_or_under(*desktop, *f)) return false;
        const fs::path target(*f);
        if (equal_no_case(target.parent_path().wstring(), *desktop) && equal_no_case(target.extension().wstring(), L".lnk"))
            return false;
    }
    return true;
}

bool share_needs_write_warning(const fs::path& path) {
    if (is_drive_root(path)) return true;
    wchar_t windir[MAX_PATH]{};
    const fs::path normal = path.lexically_normal();
    if (GetWindowsDirectoryW(windir, MAX_PATH) && equal_no_case(normal.root_name().wstring(), fs::path(windir).root_name().wstring()))
        return true;   // the Windows drive
    const auto profile = known_folder(FOLDERID_Profile);
    return !profile.empty() && same_or_under(normal.wstring(), profile.lexically_normal().wstring());
}

DriveAccess default_share_access(const fs::path& path) {
    return share_needs_write_warning(path) ? DriveAccess::ReadOnly : DriveAccess::ReadWrite;
}

std::vector<std::filesystem::path> share_protected_paths(const std::filesystem::path& root, const std::filesystem::path& bin_dir,
                                                         const std::filesystem::path& ui_dir) {
    // The runtime folders may be junctions to the storage target; their final paths cover it.
    std::vector<std::filesystem::path> out = {root, root / "runtime" / "reims-ctl" / "vms", root / "runtime" / "reims-ctl" / "installers",
                                              root / "cache" / "tmp", runtime_storage_path(root), bin_dir, ui_dir};
    // A storage move's old and new copies (the old one is no longer behind the junctions).
    for (const auto& p : move_protected_paths(root)) out.push_back(p);
    if (auto p = known_folder(FOLDERID_Profile); !p.empty()) {
        out.push_back(p / ".wsmacconfig");
        // Git's global config can name a credential helper command (security review L2).
        out.push_back(p / ".gitconfig");
        out.push_back(p / ".config" / "git");
    }
    // Git reads these instead when set.
    const auto env_dir = [](const wchar_t* var) {
        wchar_t value[MAX_PATH]{};
        const DWORD n = GetEnvironmentVariableW(var, value, MAX_PATH);
        const std::filesystem::path p = n && n < MAX_PATH ? std::filesystem::path(value) : std::filesystem::path();
        return p.is_absolute() ? p : std::filesystem::path();
    };
    if (const auto h = env_dir(L"HOME"); !h.empty()) {
        out.push_back(h / ".gitconfig");
        out.push_back(h / ".config" / "git");
    }
    if (const auto x = env_dir(L"XDG_CONFIG_HOME"); !x.empty()) out.push_back(x / "git");
    if (auto p = known_folder(FOLDERID_LocalAppData); !p.empty()) out.push_back(p / wsm::product::kDataDirName);
    if (auto p = known_folder(FOLDERID_Startup); !p.empty()) out.push_back(p);
    if (auto p = known_folder(FOLDERID_CommonStartup); !p.empty()) out.push_back(p);
    // Start menu programs (their shortcuts start programs) and PowerShell's profile scripts.
    if (auto p = known_folder(FOLDERID_Programs); !p.empty()) out.push_back(p);
    if (auto p = known_folder(FOLDERID_CommonPrograms); !p.empty()) out.push_back(p);
    if (auto p = known_folder(FOLDERID_Documents); !p.empty()) {
        out.push_back(p / "WindowsPowerShell");
        out.push_back(p / "PowerShell");
    }
    return out;
}

} // namespace wsm::runtime
