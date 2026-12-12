#include "wsm/api_router.hpp"
#include "wsm/tcp_owner.hpp"

#include <stdexcept>
#include <atomic>
#include <cctype>
#include <condition_variable>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <optional>
#include <thread>

#include <unistd.h>

namespace wsm::http {

// Shared with detached handler threads, so a stuck handler never touches a destroyed router.
// The exclusive slot belongs to the handler thread, not to dispatch: a handler that timed out
// keeps it until it returns, so two exclusive operations (e.g. reims-ctl create and delete)
// never overlap (L-102).
struct ApiRouter::State {
    std::mutex m;
    std::condition_variable cv;
    bool exclusive_held = false;
    bool exclusive_holder_stuck = false;  // holder timed out: fail fast instead of waiting
    uint64_t exclusive_holder = 0;        // ticket of the current holder
    uint64_t next_ticket = 0;
    std::atomic<int> stuck{0};  // handlers that timed out and still run

    // Waits up to timeout for the slot; returns the holder ticket, or 0 when busy.
    uint64_t acquire(std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lock(m);
        cv.wait_for(lock, timeout, [&] { return !exclusive_held || exclusive_holder_stuck; });
        if (exclusive_held) return 0;
        exclusive_held = true;
        exclusive_holder_stuck = false;
        exclusive_holder = ++next_ticket;
        return exclusive_holder;
    }
    void release(uint64_t ticket) {
        std::lock_guard<std::mutex> lock(m);
        if (!exclusive_held || exclusive_holder != ticket) return;
        exclusive_held = false;
        exclusive_holder_stuck = false;
        cv.notify_all();
    }
    void mark_stuck(uint64_t ticket) {
        std::lock_guard<std::mutex> lock(m);
        if (exclusive_held && exclusive_holder == ticket) {
            exclusive_holder_stuck = true;
            cv.notify_all();
        }
    }
};

namespace {

constexpr int kMaxStuckHandlers = 8;

struct ResultSlot {
    std::mutex m;
    std::condition_variable cv;
    std::optional<HttpResponse> response;
    bool abandoned = false;
};

HttpResponse error_response(int status, const char* text) {
    return json_response(status, {{"ok", false}, {"error", text}});
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool constant_time_equal(const std::string& a, const std::string& b) {
    // Runs over the expected length whatever the input, so timing does not reveal a prefix match.
    unsigned diff = static_cast<unsigned>(a.size() ^ b.size());
    for (size_t i = 0; i < a.size(); ++i)
        diff |= static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(i < b.size() ? b[i] : 0);
    return diff == 0;
}

bool path_matches(const std::string& pattern, const std::string& path) {
    if (pattern.size() >= 2 && pattern.compare(pattern.size() - 2, 2, "/*") == 0)
        return path.compare(0, pattern.size() - 1, pattern, 0, pattern.size() - 1) == 0;
    return pattern == path;
}

HttpResponse run_handler(const Handler& handler, const HttpRequest& req, const nlohmann::json& body) {
    try {
        return handler(req, body);
    } catch (const nlohmann::json::exception& e) {
        std::cerr << "[api] " << req.method << " " << req.path << ": invalid body: " << e.what() << "\n";
        return error_response(400, "Invalid request body.");
    } catch (const std::exception& e) {
        std::cerr << "[api] " << req.method << " " << req.path << " failed: " << e.what() << "\n";
    } catch (...) {
        std::cerr << "[api] " << req.method << " " << req.path << " failed with a non-standard exception\n";
    }
    return error_response(500, "Internal error.");
}

} // namespace

HttpResponse json_response(int status, const nlohmann::json& j) {
    HttpResponse r;
    r.status = status;
    r.body = j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    return r;
}

ApiRouter::ApiRouter(std::string token, uint16_t port)
    : token_(std::move(token)), port_(port), state_(std::make_shared<State>()) {}

void ApiRouter::add(Route r) {
    // A route registered twice would silently shadow one handler (the W7/M3 theme route did): fail loudly at start-up.
    for (const auto& e : routes_)
        if (e.method == r.method && e.path == r.path) throw std::logic_error("route registered twice: " + r.method + " " + r.path);
    routes_.push_back(std::move(r));
}

bool is_qemu_image(std::string_view image_path) {
    const size_t slash = image_path.rfind('/');
    const std::string_view name = slash == std::string_view::npos ? image_path : image_path.substr(slash + 1);
    constexpr std::string_view prefix = "qemu-system";
    return name.size() > prefix.size() && name.starts_with(prefix);   // case-sensitive: Linux names
}

bool peer_is_guest_at(const HttpRequest& req, const std::filesystem::path& proc) {
    if (req.peer_port == 0) return false;
    // A shared socket is the host's only if every owner is readable and none is QEMU. No owner
    // at all is another user's process, or QEMU's slirp socket we cannot see: fail closed.
    const auto owners = wsm::core::loopback_tcp_owners(req.peer_port, req.local_port, proc);
    if (owners.empty()) return true;
    for (const pid_t owner : owners) {
        if (owner == getpid()) continue;
        std::error_code ec;
        const std::filesystem::path image = std::filesystem::read_symlink(proc / std::to_string(owner) / "exe", ec);
        if (ec || is_qemu_image(image.string())) return true;
    }
    return false;
}

bool peer_is_guest(const HttpRequest& req) { return peer_is_guest_at(req, "/proc"); }

HttpResponse ApiRouter::dispatch(const HttpRequest& req) const {
    const std::string port = std::to_string(port_);
    const bool guest = guest_detector_ && guest_detector_(req);
    const std::string host = lower(req.header("host"));
    // The guest reaches the host's loopback as 10.0.2.2; Host alone never makes a request a
    // guest one (the guest chooses it), so this check is defence in depth only.
    const bool host_ok = host == "127.0.0.1:" + port || host == "localhost:" + port || (guest && host == "10.0.2.2:" + port);
    if (!host_ok) return error_response(403, "Forbidden host.");
    const std::string origin = req.header("origin");
    if (req.headers.count("origin") && origin != "http://127.0.0.1:" + port) return error_response(403, "Forbidden origin.");
    if (req.method == "OPTIONS") return error_response(405, "Method not allowed.");

    const Route* route = nullptr;
    bool path_known = false;
    for (const Route& r : routes_) {
        if (!path_matches(r.path, req.path)) continue;
        path_known = true;
        if (r.method == req.method) { route = &r; break; }
    }
    if (guest && (!route || !route->guest_reachable)) return error_response(403, "Forbidden.");
    if (!route) return path_known ? error_response(405, "Method not allowed.") : error_response(404, "Not found.");
    if (!route->guest_token.empty() && req.headers.count("origin")) return error_response(403, "Forbidden origin.");
    const std::string& expected = route->guest_token.empty() ? token_ : route->guest_token;

    if (!route->is_public && !constant_time_equal("Bearer " + expected, req.header("authorization"))) {
        HttpResponse r = error_response(401, "Unauthorized.");
        r.headers.emplace_back("WWW-Authenticate", "Bearer");
        return r;
    }

    nlohmann::json body = nlohmann::json::object();
    if (req.method == "POST") {
        std::string media = req.header("content-type");
        media = lower(media.substr(0, media.find(';')));
        while (!media.empty() && (media.back() == ' ' || media.back() == '\t')) media.pop_back();
        if (media != "application/json") return error_response(415, "Use application/json.");
        body = nlohmann::json::parse(req.body, nullptr, false);
        if (body.is_discarded() || !body.is_object()) return error_response(400, "Invalid JSON body.");
    }

    if (!route->ignores_stuck_cap && state_->stuck.load() >= kMaxStuckHandlers) return error_response(503, "Too many stuck requests.");
    const uint64_t ticket = route->exclusive ? state_->acquire(route->timeout) : 0;
    if (route->exclusive && ticket == 0) return error_response(503, "Busy, try again.");

    auto slot = std::make_shared<ResultSlot>();
    try {
        std::thread([slot, state = state_, handler = route->handler, req, body, ticket] {
            HttpResponse r = run_handler(handler, req, body);
            if (ticket) state->release(ticket);
            std::lock_guard<std::mutex> lock(slot->m);
            if (slot->abandoned) state->stuck.fetch_sub(1);
            slot->response = std::move(r);
            slot->cv.notify_one();
        }).detach();
    } catch (const std::system_error& e) {
        std::cerr << "[api] cannot start handler thread: " << e.what() << "\n";
        if (ticket) state_->release(ticket);
        return error_response(500, "Internal error.");
    }

    std::unique_lock<std::mutex> lock(slot->m);
    if (!slot->cv.wait_for(lock, route->timeout, [&] { return slot->response.has_value(); })) {
        slot->abandoned = true;
        state_->stuck.fetch_add(1);
        if (ticket) state_->mark_stuck(ticket);
        std::cerr << "[api] " << req.method << " " << req.path << " timed out\n";
        return error_response(504, "Timed out.");
    }
    return std::move(*slot->response);
}

} // namespace wsm::http
