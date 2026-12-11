#pragma once
// quince-manager's display-free logic (P3 M1): the quince:// proxy checks, navigation, the page
// bridge, the L-326 quit marker and the quit wait. No GTK here, so CTest runs it headless.
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace wsm::manager {

// "quince://app/<rest>" -> "/<rest>" (query kept, fragment dropped); nullopt for another host,
// "//" after the host, or CR, LF or NUL (raw or %-encoded).
std::optional<std::string> api_path_for(std::string_view uri);

struct ProxyRequest { std::string method, path, content_type; size_t body_size = 0; };
// "" when the proxy may send it; else the HTTP status to answer locally: "400" (path not "/..." or
// starting "//", over 2048 bytes, or a ".." segment), "404" (not quinced's page or API, or
// /api/quit, which only the bridge sends), "405" (method not GET or POST), "413" (body > 16 MiB),
// "415" (POST whose content_type does not start with "application/json").
std::string proxy_request_error(const ProxyRequest&);

enum class Nav { Load, External, Deny };
Nav navigation(std::string_view uri, bool user_gesture);   // Load: quince://app/*; External: http(s) with a gesture; else Deny

// A dropped file's path the Manager may hand to the page (which runs the one install): absolute, at most
// 4096 bytes, no control characters.
bool drop_path_ok(std::string_view path);

struct BridgeMsg { enum Kind { PasswordGet, PasswordSet, Theme, Quit, Capabilities, Ignore } kind; std::string arg; };
// "runtime-password:get"; "runtime-password:set:<pw>" (pw may hold ':'); "runtime-password:capabilities";
// "theme:light|dark|system"; "quit"; else Ignore
BridgeMsg parse_bridge(std::string_view message);

// L-326 on Linux: quinced writes <runtime_socket_dir(root)>/quinced.quitting (its pid, 0600, temp
// file + rename) when a quit is requested, and removes it as its last step. False for an empty
// dir or when something other than a regular file is at the marker path (a planted symlink).
std::filesystem::path quit_marker_path(const std::filesystem::path& runtime_dir);
bool write_quit_marker(const std::filesystem::path& runtime_dir, pid_t pid);
// True only when the marker parses as a pid and exe_of(pid) (readlink /proc/<pid>/exe in production)
// names a file called "quinced". A stale marker (dead pid, another program) is false.
bool quinced_quitting(const std::filesystem::path& runtime_dir, const std::function<std::string(pid_t)>& exe_of);

enum class QuitNext { Wait, Exit, Restart, GiveUp };
// The Manager after its own "Quit Quince": wait for quinced to exit; then Restart if the user
// started the Manager again meanwhile (reopen), else Exit. GiveUp after limit_ms (240000: the unit's TimeoutStopSec).
QuitNext quit_next(bool daemon_gone, bool reopen, uint64_t waited_ms, uint64_t limit_ms);

} // namespace wsm::manager
