#include "manager_logic.hpp"

#include "wsm/product.hpp"
#include "wsm/secret_file.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <charconv>

namespace wsm::manager {

namespace {
constexpr std::string_view kOrigin = "quince://app/";

bool starts_with_ci(std::string_view s, std::string_view prefix) {
    return s.size() >= prefix.size() && std::equal(prefix.begin(), prefix.end(), s.begin(), [](char a, char b) {
        return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
    });
}

// CR, LF or NUL, raw or %-encoded: never part of a request line quinced gets.
bool has_line_break(std::string_view s) {
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\r' || s[i] == '\n' || s[i] == '\0') return true;
        if (s[i] == '%' && (starts_with_ci(s.substr(i), "%0d") || starts_with_ci(s.substr(i), "%0a") ||
                            starts_with_ci(s.substr(i), "%00"))) return true;
    }
    return false;
}
} // namespace

std::optional<std::string> api_path_for(std::string_view uri) {
    if (uri.substr(0, kOrigin.size()) != kOrigin || has_line_break(uri)) return std::nullopt;
    std::string_view rest = uri.substr(kOrigin.size());
    if (!rest.empty() && rest[0] == '/') return std::nullopt;
    rest = rest.substr(0, rest.find('#'));
    return "/" + std::string(rest);
}

std::string proxy_request_error(const ProxyRequest& r) {
    if (r.method != "GET" && r.method != "POST") return "405";
    const std::string_view path = r.path;
    if (path.empty() || path[0] != '/' || path.substr(0, 2) == "//" || path.size() > 2048 || has_line_break(path)) return "400";
    const std::string_view bare = path.substr(0, path.find('?'));
    for (size_t at = 0; at != std::string_view::npos;) {
        const size_t next = bare.find('/', at + 1);
        if (bare.substr(at + 1, next == std::string_view::npos ? std::string_view::npos : next - at - 1) == "..") return "400";
        at = next;
    }
    // quinced's page and API only (no open proxy); /api/quit only from the bridge, so the Manager waits (L-326).
    const bool page = bare == "/" || bare == "/index.html" || bare == "/setup" || bare == "/setup.html" ||
                      bare.substr(0, 4) == "/ui/";
    if ((!page && bare.substr(0, 5) != "/api/") || bare == "/api/quit") return "404";
    if (r.body_size > (16u << 20)) return "413";
    if (r.method == "POST" && !starts_with_ci(r.content_type, "application/json")) return "415";
    return {};
}

Nav navigation(std::string_view uri, bool user_gesture) {
    if (api_path_for(uri)) return Nav::Load;
    if (user_gesture && (starts_with_ci(uri, "https://") || starts_with_ci(uri, "http://"))) return Nav::External;
    return Nav::Deny;
}

bool drop_path_ok(std::string_view p) {
    return !p.empty() && p.size() <= 4096 && p[0] == '/' && std::none_of(p.begin(), p.end(), [](unsigned char c) { return c < 32 || c == 127; });
}

BridgeMsg parse_bridge(std::string_view m) {
    constexpr std::string_view set = "runtime-password:set:";
    if (m == "runtime-password:get") return {BridgeMsg::PasswordGet, {}};
    if (m == "runtime-password:capabilities") return {BridgeMsg::Capabilities, {}};
    if (m.substr(0, set.size()) == set) return {BridgeMsg::PasswordSet, std::string(m.substr(set.size()))};
    if (m == "theme:light" || m == "theme:dark" || m == "theme:system") return {BridgeMsg::Theme, std::string(m.substr(6))};
    if (m == "quit") return {BridgeMsg::Quit, {}};
    return {BridgeMsg::Ignore, {}};
}

std::filesystem::path quit_marker_path(const std::filesystem::path& runtime_dir) {
    return runtime_dir / wsm::product::kQuitMarker;
}

bool write_quit_marker(const std::filesystem::path& runtime_dir, pid_t pid) {
    if (runtime_dir.empty()) return false;
    const auto marker = quit_marker_path(runtime_dir);
    struct stat st{};
    // rename() would replace a planted symlink without following it; refuse it outright instead.
    if (::lstat(marker.c_str(), &st) == 0 && !S_ISREG(st.st_mode)) return false;
    return wsm::core::write_secret_file(marker, std::to_string(pid));
}

bool quinced_quitting(const std::filesystem::path& runtime_dir, const std::function<std::string(pid_t)>& exe_of) {
    if (runtime_dir.empty()) return false;
    const auto text = wsm::core::read_secret_file(quit_marker_path(runtime_dir));
    if (!text || text->empty()) return false;
    pid_t pid = 0;
    const auto [end, ec] = std::from_chars(text->data(), text->data() + text->size(), pid);
    if (ec != std::errc() || end != text->data() + text->size() || pid <= 0) return false;
    std::string exe = exe_of(pid);
    constexpr std::string_view deleted = " (deleted)";   // /proc/<pid>/exe of a binary replaced by a rebuild
    if (exe.size() > deleted.size() && exe.ends_with(deleted)) exe.resize(exe.size() - deleted.size());
    return !exe.empty() && std::filesystem::path(exe).filename() == wsm::product::kDaemonExe;
}

QuitNext quit_next(bool daemon_gone, bool reopen, uint64_t waited_ms, uint64_t limit_ms) {
    if (daemon_gone) return reopen ? QuitNext::Restart : QuitNext::Exit;
    return waited_ms >= limit_ms ? QuitNext::GiveUp : QuitNext::Wait;
}

} // namespace wsm::manager
