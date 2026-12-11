#pragma once
// Helpers shared by quinced's route files (wsmd_routes.cpp, wsmd_routes_interop.cpp). Internal: not
// under include/. Moved from wsmd_routes.cpp's anonymous namespace by P2 D1 (R1), unchanged.
#include "wsm/api_router.hpp"

#include <chrono>
#include <fstream>
#include <sstream>
#include <string>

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

} // namespace wsm::runtime::routes_internal
