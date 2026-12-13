#pragma once
// Helpers shared by quinced's route files (wsmd_routes.cpp, wsmd_routes_{interop,desktop}.cpp). Internal: not
// under include/. Moved from wsmd_routes.cpp's anonymous namespace by P2 D1 (R1), unchanged.
#include "wsm/api_router.hpp"
#include "wsm/wsmd_routes.hpp"
#include "wsm/host_proxy.hpp"

#include <chrono>
#include <fstream>
#include <functional>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>

namespace wsm::runtime {
// P3 N2: the host proxy as read through ctx's gsettings runner (defined in wsmd_routes.cpp); tests never reach the real dconf.
HostProxy host_proxy_for(WsmdContext& ctx);
}

namespace wsm::runtime::routes_internal {

inline constexpr std::chrono::milliseconds kDefault = std::chrono::seconds(10);

inline wsm::http::HttpResponse busy_response() { return wsm::http::json_response(409, {{"ok", false}, {"error", "Busy, try again."}}); }

inline std::string read_file_text(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// L-319: the library is the selected instance's app list; call after every select (P4 R1: moved
// here from wsmd_routes.cpp for the instances group, unchanged).
inline void follow_instance_apps(WsmdContext& ctx) {
    std::lock_guard<std::mutex> lock(ctx.apps_mu);
    ctx.apps = AppRegistry(instance_apps_file(ctx.runtime.current()));
    ctx.apps.load();
}

// P3 W7: moved here from wsmd_routes.cpp for the desktop group, unchanged.
// Registry lookup under apps_mu (the installer thread writes the registry too).
inline bool find_app(WsmdContext& ctx, const std::string& id, AppBundleInfo& info) {
    std::lock_guard<std::mutex> lock(ctx.apps_mu);
    return ctx.apps.find(id, info);
}

// {"qcode":"[a-z0-9_]{1,32}"}; nullopt when the pattern does not match.
inline std::optional<std::string> qcode_field(const nlohmann::json& j) {
    std::string q = j.at("qcode").get<std::string>();
    if (q.empty() || q.size() > 32) return std::nullopt;
    for (char c : q)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return std::nullopt;
    return q;
}

// Long operations run as jobs (TD-04): the request answers 202 {"ok":true,"job":<id>} at once,
// and the job's result is the JSON body the route used to return. A job of the same kind that
// is still running is joined instead of started twice.
using JobKind = std::function<std::string(const nlohmann::json&)>;

inline JobKind fixed_kind(const char* kind) {
    return [kind](const nlohmann::json&) { return std::string(kind); };
}

// serial: the job changes VM, disk or setup state. It never runs beside setup or a serial
// job of another kind (L-106); both checks run inside exclusive routes, so they cannot race.
inline wsm::http::Handler as_job(WsmdContext& ctx, JobKind kind, wsm::http::Handler work, bool serial = false) {
    return [&ctx, kind = std::move(kind), work = std::move(work), serial](const wsm::http::HttpRequest& req, const nlohmann::json& j) {
        // Auto-update: no job begins while an update is being applied (the restart would end it).
        std::lock_guard<std::mutex> gate(ctx.update_gate);
        if (const auto why = ctx.runtime.start_block(); !why.empty()) return wsm::http::json_response(409, {{"ok", false}, {"error", why}});
        if (serial && ctx.provisioner.busy()) return busy_response();
        const uint64_t id = ctx.jobs.start(kind(j), [work, req, j] {
            const wsm::http::HttpResponse r = work(req, j);
            nlohmann::json body = nlohmann::json::parse(r.body, nullptr, false);
            return body.is_discarded() ? nlohmann::json{{"ok", false}, {"error", "Internal error."}} : body;
        }, serial);
        if (id == 0) return busy_response();
        return wsm::http::json_response(202, {{"ok", true}, {"job", id}});
    };
}

inline wsm::http::Handler serial_job(WsmdContext& ctx, JobKind kind, wsm::http::Handler work) {
    return as_job(ctx, std::move(kind), std::move(work), true);
}

} // namespace wsm::runtime::routes_internal

namespace wsm::runtime {
// Runs a shell command in macOS (run_guest_command of wsmd_routes.cpp): its exit code, -1 when not connected.
using GuestCommand = std::function<int(const std::string&, std::string*)>;
// P3 D1 (wsmd_routes_storage.cpp): /api/settings/storage*, /api/settings/disk and /api/vm/compact.
// register_wsmd_routes calls it.
void register_storage_routes(wsm::http::ApiRouter& router, WsmdContext& ctx, GuestCommand guest_command);
} // namespace wsm::runtime
