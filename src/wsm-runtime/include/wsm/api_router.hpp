#pragma once
// Route table for the loopback API with its security gates (TD-01, TD-40). dispatch() checks,
// in order: guest connection, Host, Origin, OPTIONS, route lookup, guest reachability, bearer
// token, JSON content type and body, the exclusive lock, then runs the handler on its own thread
// with the route's timeout.
#include "wsm/http_message.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace wsm::http {

// body is the parsed JSON object for POST and an empty object otherwise.
using Handler = std::function<HttpResponse(const HttpRequest&, const nlohmann::json& body)>;

struct Route {
    std::string method;
    std::string path;  // a trailing "/*" matches by prefix
    Handler handler;
    std::chrono::milliseconds timeout{10000};
    bool exclusive = true;   // serialised with every other exclusive route
    bool is_public = false;  // served without the bearer token
    // Reachable from the macOS guest (a QEMU-owned connection, Host 10.0.2.2:<port>). Every
    // other route answers a guest 403, whatever its Host header or token (H5).
    bool guest_reachable = false;
    // Served even when the stuck-handler cap is reached (health, setup cancel): the way out
    // must not be blocked by what it is meant to stop.
    bool ignores_stuck_cap = false;
    // Non-empty (P2 interop, with guest_reachable): only this token authenticates, never the
    // API token, and any Origin is refused.
    std::string guest_token;
};

// Decides whether a request came from the macOS guest.
using GuestDetector = std::function<bool(const HttpRequest&)>;

// True when the image file name (after the last '/') starts with "qemu-system", case-sensitive
// (any QEMU, also Quince's own).
bool is_qemu_image(std::string_view image_path);
// The default GuestDetector. False for an in-process request (peer_port 0). Otherwise true
// unless every owner of the client end of the loopback connection is this process or a
// readable non-QEMU process: QEMU's slirp carries the guest's connections to 10.0.2.2, and
// an owner that cannot be found or queried counts as the guest (fail closed).
bool peer_is_guest(const HttpRequest& req);
// The same, reading <proc> instead of /proc (tests).
bool peer_is_guest_at(const HttpRequest& req, const std::filesystem::path& proc);

class ApiRouter {
public:
    ApiRouter(std::string token, uint16_t port);
    void add(Route r);
    // Replaces peer_is_guest (tests inject a fake).
    void set_guest_detector(GuestDetector d) { guest_detector_ = std::move(d); }
    HttpResponse dispatch(const HttpRequest& req) const;

private:
    struct State;
    std::string token_;
    uint16_t port_;
    std::vector<Route> routes_;
    GuestDetector guest_detector_ = peer_is_guest;
    std::shared_ptr<State> state_;
};

// JSON body with the given status; invalid UTF-8 in strings is replaced, never thrown.
HttpResponse json_response(int status, const nlohmann::json& j);

} // namespace wsm::http
