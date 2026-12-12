#include "wsm/log_file.hpp"

#include <regex>

namespace wsm::runtime {

std::string redact_log_line(const std::string& line) {
    static const std::regex hex_segment("/[0-9A-Fa-f]{32}([0-9A-Fa-f]{32})?(?=[/\\s\"'?&#]|$)");
    static const std::regex token_param("([?&#][A-Za-z_-]*token=)[^&#\\s\"']+", std::regex::icase);
    static const std::regex bearer("Bearer\\s+\\S+", std::regex::icase);
    // "password=x", "guest_password": "x", "passwd: x", "secret = x": the value, quoted or not.
    static const std::regex password("((?:pass(?:word|wd)|secret)[A-Za-z_-]*\"?\\s*[:=]\\s*\"?)[^\\s\"'&,;]+", std::regex::icase);
    const std::string no_params = std::regex_replace(std::regex_replace(line, token_param, "$1<redacted>"), password, "$1<redacted>");
    return std::regex_replace(std::regex_replace(no_params, hex_segment, "/<redacted>"), bearer, "Bearer <redacted>");
}

} // namespace wsm::runtime
