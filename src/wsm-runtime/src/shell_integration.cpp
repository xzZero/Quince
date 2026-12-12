#include "wsm/shell_integration.hpp"
#include "wsm/child_processes.hpp"
#include "wsm/doc_types.hpp"
#include "wsm/icon_png.hpp"
#include "wsm/paths.hpp"
#include "wsm/product.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>

namespace wsm::runtime {

namespace fs = std::filesystem;

namespace {

constexpr const char* kMarker = "X-Quince-Bundle=";
constexpr const char* kInstallFile = "quince-install.desktop";
// Final review M6: only the two Apple types. zip and tar are not claimed: "Open With" for every archive would
// offer Quince (and a desktop with no archive tool could make it the default) even with associations off.
constexpr const char* kInstallTypes = "application/x-apple-diskimage;application/x-xar;";

// Length of the well-formed UTF-8 sequence at s[i] (no overlongs, surrogates or > U+10FFFF), else 0.
size_t utf8_len(std::string_view s, size_t i) {
    const auto b = [&](size_t k) { return static_cast<unsigned char>(s[i + k]); };
    const unsigned char c = b(0);
    const size_t left = s.size() - i;
    const auto cont = [&](size_t k) { return (b(k) & 0xC0) == 0x80; };
    if (c < 0x80) return 1;
    if (c >= 0xC2 && c <= 0xDF) return left >= 2 && cont(1) ? 2 : 0;
    if (c >= 0xE0 && c <= 0xEF) {
        if (left < 3 || !cont(1) || !cont(2)) return 0;
        if (c == 0xE0 && b(1) < 0xA0) return 0;
        if (c == 0xED && b(1) > 0x9F) return 0;
        return 3;
    }
    if (c >= 0xF0 && c <= 0xF4) {
        if (left < 4 || !cont(1) || !cont(2) || !cont(3)) return 0;
        if (c == 0xF0 && b(1) < 0x90) return 0;
        if (c == 0xF4 && b(1) > 0x8F) return 0;
        return 4;
    }
    return 0;
}

bool has_control(const std::string& s) {
    for (unsigned char c : s) if (c < 0x20 || c == 0x7F) return true;
    return false;
}

bool mime_ok(const std::string& t) { return valid_mime_type(t); }

std::string read_all(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

// The X-Quince-Bundle value of a desktop file's text, "" when absent.
std::string marker_of(const std::string& text) {
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);)
        if (line.rfind(kMarker, 0) == 0) return line.substr(std::string_view(kMarker).size());
    return {};
}

// A regular file we did not write (no marker) is left alone; anything else at path is replaced by rename.
bool foreign_file(const fs::path& path) {
    struct stat st{};
    if (::lstat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return false;
    return marker_of(read_all(path)).empty();
}

void write_atomic(const fs::path& dir, const std::string& name, const std::string& text) {
    const fs::path dest = dir / name;
    if (foreign_file(dest)) return;
    struct stat st{};
    if (::lstat(dest.c_str(), &st) == 0 && S_ISREG(st.st_mode) && read_all(dest) == text) return;
    // A temp name of its own per write, so two writers never share one.
    std::string tmpl = (dir / ("." + name + ".XXXXXX")).string();
    const int fd = ::mkostemp(tmpl.data(), O_CLOEXEC);   // never inherited by a child spawned meanwhile
    if (fd < 0) return;
    ::fchmod(fd, 0644);
    const fs::path tmp = tmpl;
    bool ok = true;
    for (size_t done = 0; ok && done < text.size();) {
        const ssize_t n = ::write(fd, text.data() + done, text.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) ok = false; else done += static_cast<size_t>(n);
    }
    ::close(fd);
    if (!ok || ::rename(tmp.c_str(), dest.c_str()) != 0) ::unlink(tmp.c_str());
}

int run_default(const std::vector<std::string>& argv) {
    const pid_t pid = spawn_owned(argv);
    if (pid < 0) return -1;
    const auto rc = wait_owned(pid, std::chrono::seconds(10));
    if (!rc) { kill_owned(pid, std::chrono::seconds(1)); return -1; }
    return *rc;
}

} // namespace

std::string desktop_file_id(std::string_view bundle) { return std::string(product::kAppIdPrefix).append(bundle) + ".desktop"; }

std::string desktop_string(std::string_view s, std::string_view fallback) {
    std::string out;
    for (size_t i = 0; i < s.size();) {
        const size_t n = utf8_len(s, i);
        if (n == 0) { out += "\xEF\xBF\xBD"; ++i; continue; }
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x20 || c == 0x7F || (n == 2 && c == 0xC2 && static_cast<unsigned char>(s[i + 1]) < 0xA0)) out += ' ';
        else out.append(s.substr(i, n));
        i += n;
    }
    const auto b = out.find_first_not_of(' ');
    if (b == std::string::npos) return std::string(fallback);
    out = out.substr(b, out.find_last_not_of(' ') - b + 1);
    std::string esc;
    for (size_t i = 0; i < out.size();) {
        const size_t n = utf8_len(out, i);   // out is valid UTF-8 now
        if (esc.size() + (out[i] == '\\' ? 2 : n) > 128) break;
        if (out[i] == '\\') esc += "\\\\"; else esc.append(out, i, n);
        i += n;
    }
    const auto e = esc.find_last_not_of(' ');
    return e == std::string::npos ? std::string(fallback) : esc.substr(0, e + 1);
}

// A desktop-entry string value (TryExec=, Icon=): the backslash is its one escape here (control characters are refused).
static std::string desktop_string_value(const std::string& s) {
    std::string out;
    for (char c : s) out += c == '\\' ? std::string("\\\\") : std::string(1, c);
    return out;
}

std::string desktop_exec_quote(const std::string& path) {
    std::string out = "\"";
    for (char c : path) {
        if (c == '\\') out += "\\\\\\\\";   // the string escape (\\) first, then the quoting rule (\\): four
        else if (c == '"' || c == '`' || c == '$') out += std::string("\\\\") + c;   // \\" in the file: the string escape gives \", the quoting rule "
        else if (c == '%') out += "%%";
        else out += c;
    }
    return out + "\"";
}

std::string desktop_entry_text(const DesktopEntry& e, const fs::path& launcher_exe) {
    if (!valid_desktop_bundle_id(e.bundle_id) || has_control(launcher_exe.string())) return {};
    std::string types;
    for (const auto& t : e.mime_types) if (mime_ok(t)) types += t + ";";
    const std::string id = product::kAppIdPrefix + e.bundle_id;
    const bool own_icon = !e.icon_path.empty() && e.icon_path[0] == '/' && !has_control(e.icon_path);
    return "[Desktop Entry]\nType=Application\nVersion=1.5\nName=" + desktop_string(e.name, e.bundle_id) +
           "\nComment=macOS app in Quince\nExec=" + desktop_exec_quote(launcher_exe.string()) + " " + e.bundle_id +
           " %U\nTryExec=" + desktop_string_value(launcher_exe.string()) + "\nIcon=" + (own_icon ? desktop_string_value(e.icon_path) : id) + "\nStartupWMClass=" + id + "\nStartupNotify=true\n" +
           (types.empty() ? "" : "MimeType=" + types + "\n") + kMarker + e.bundle_id + "\n";
}

LauncherPaths launcher_paths() {
    LauncherPaths p;
    const auto data = core::xdg_dir("XDG_DATA_HOME", ".local/share");
    if (data.empty()) return p;
    p.apps_dir = data / "applications";
    p.icons_dir = data / "icons/hicolor";
    // C1 (P8): in an AppImage the stable links, never the per-run mount; not installed, nothing is written.
    p.launcher_exe = core::stable_tool_path(product::kLauncherExe);
    if (p.launcher_exe.empty()) return {};
    const char* image = std::getenv("APPIMAGE");
    if (!image || !*image) p.manager_exe = core::stable_tool_path(product::kManagerExe);   // AppRun install writes the AppImage's own
    return p;
}

void sync_app_launchers(const LauncherPaths& lp, const std::vector<AppBundleInfo>& apps,
                        const std::function<void(const std::string&)>& install_icons,
                        const std::function<void(const std::string&)>& remove_icons, const RunFn& run) {
    if (lp.apps_dir.empty()) return;
    std::error_code ec;
    fs::create_directories(lp.apps_dir, ec);
    std::map<std::string, std::string> wanted;   // file name -> text
    for (const auto& a : apps) {
        auto types = a.mime_types;   // sorted and unique whatever the registry held
        std::sort(types.begin(), types.end());
        types.erase(std::unique(types.begin(), types.end()), types.end());
        if (install_icons && valid_desktop_bundle_id(a.id)) install_icons(a.id);   // before the entry: Icon= may point at the fallback file
        const fs::path own = custom_icon_file(lp.icons_dir, a.id);
        std::error_code iec;
        const std::string text = desktop_entry_text({a.id, a.name, types, !own.empty() && fs::is_regular_file(own, iec) ? own.string() : std::string()}, lp.launcher_exe);
        if (text.empty()) continue;
        wanted[desktop_file_id(a.id)] = text;
    }
    const std::string q = desktop_exec_quote(lp.launcher_exe.string());
    wanted[kInstallFile] = "[Desktop Entry]\nType=Application\nVersion=1.5\nName=Install with Quince\nNoDisplay=true\nExec=" + q +
                           " --install %f\nTryExec=" + desktop_string_value(lp.launcher_exe.string()) + "\nIcon=quince\nMimeType=" + kInstallTypes +
                           "\n" + kMarker + "quince-install\n";
    if (!lp.manager_exe.empty() && !has_control(lp.manager_exe.string()))
        wanted[std::string(product::kManagerAppId) + ".desktop"] =
            "[Desktop Entry]\nType=Application\nVersion=1.5\nName=Quince\nComment=macOS apps on Linux\nExec=" +
            desktop_exec_quote(lp.manager_exe.string()) + "\nTryExec=" + desktop_string_value(lp.manager_exe.string()) +
            "\nIcon=quince\nStartupWMClass=" + product::kManagerAppId + "\nCategories=System;Emulator;\n" + kMarker +
            product::kManagerAppId + "\n";
    if (has_control(lp.launcher_exe.string())) wanted.erase(kInstallFile);

    for (fs::directory_iterator it(lp.apps_dir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name.rfind(product::kAppIdPrefix, 0) != 0 || !name.ends_with(".desktop") || wanted.count(name)) continue;
        struct stat st{};
        if (::lstat(it->path().c_str(), &st) != 0 || !S_ISREG(st.st_mode)) continue;
        const std::string id = marker_of(read_all(it->path()));
        if (id.empty()) continue;   // not ours
        ::unlink(it->path().c_str());
        if (remove_icons && valid_desktop_bundle_id(id)) remove_icons(id);
    }
    // A crash mid-write leaves ".quince.….desktop.XXXXXX"; no writer is live here (sync holds the lock).
    for (fs::directory_iterator it(lp.apps_dir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string n = it->path().filename().string();
        const size_t d = n.rfind(".desktop.");
        if (n.rfind(".quince", 0) == 0 && d != std::string::npos && n.size() - d == 15) ::unlink(it->path().c_str());
    }
    for (const auto& [name, text] : wanted) write_atomic(lp.apps_dir, name, text);

    if (run || fs::exists("/usr/bin/update-desktop-database", ec))   // an injected run is always called
        (run ? run : RunFn(run_default))({"/usr/bin/update-desktop-database", "-q", lp.apps_dir.string()});
}

void LauncherSync::sync(const std::string& except) const {
    if (prefetch && except.empty()) prefetch();   // never while holding mu: a slow guest must not block removals
    std::lock_guard<std::mutex> lk(mu);   // list and writes together: no sync recreates what another removed
    auto apps = list ? list() : std::vector<AppBundleInfo>{};
    std::erase_if(apps, [&](const AppBundleInfo& a) { return a.id == except; });
    sync_app_launchers(paths, apps, install_icons, remove_icons, run);
}

void LauncherSync::on_installed(const std::vector<std::string>& ids, bool open_after) const {
    sync();
    if (open_after && launch && !ids.empty()) launch(ids.front());
}

bool set_install_associations(bool on, const RunFn& run, const fs::path& mimeapps) {
    if (on)
        return (run ? run : RunFn(run_default))({"/usr/bin/xdg-mime", "default", kInstallFile, "application/x-apple-diskimage",
                                                  "application/x-xar"}) == 0;
    fs::path file = mimeapps;
    if (file.empty()) {
        const auto cfg = core::xdg_dir("XDG_CONFIG_HOME", ".config");
        if (cfg.empty()) return false;
        file = cfg / "mimeapps.list";
    }
    std::error_code ec;
    if (!fs::exists(file, ec)) return true;
    const std::string text = read_all(file);
    std::string out;
    bool in_defaults = false, changed = false;
    for (size_t pos = 0; pos < text.size();) {
        const size_t nl = text.find('\n', pos);
        const size_t end = nl == std::string::npos ? text.size() : nl + 1;
        const std::string line = text.substr(pos, end - pos);
        pos = end;
        if (!line.empty() && line[0] == '[') in_defaults = line.rfind("[Default Applications]", 0) == 0;
        const auto eq = line.find('=');
        if (in_defaults && eq != std::string::npos) {
            std::string v = line.substr(eq + 1);
            while (!v.empty() && (v.back() == '\n' || v.back() == '\r' || v.back() == ';' || v.back() == ' ')) v.pop_back();
            if (v == kInstallFile) { changed = true; continue; }
        }
        out += line;
    }
    if (!changed) return true;
    const fs::path tmp = file.string() + ".quince-tmp";
    { std::ofstream o(tmp, std::ios::binary | std::ios::trunc); o << out; if (!o) return false; }
    fs::permissions(tmp, fs::status(file, ec).permissions(), ec);
    if (::rename(tmp.c_str(), file.c_str()) != 0) { ::unlink(tmp.c_str()); return false; }
    return true;
}

} // namespace wsm::runtime
