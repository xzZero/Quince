#pragma once
// HTTP/1.x request parsing and response serialisation for the loopback API.
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace wsm::http {

struct HttpRequest {
    std::string method, path, query, body;
    std::map<std::string, std::string> headers;  // names lower-cased
    // The TCP connection it came on (HttpServer sets them); 0 = not from a socket (in-process).
    uint16_t peer_port = 0, local_port = 0;
    // Value of the header with this lower-case name, or "" when absent.
    std::string header(std::string_view lower_name) const;
};

struct HttpResponse {
    int status = 200;
    std::string body;
    std::string content_type = "application/json";
    std::vector<std::pair<std::string, std::string>> headers;
};

// nullopt on: no "\r\n\r\n"; a request line without exactly 3 tokens; a version other than
// HTTP/1.0 or HTTP/1.1; a malformed header line; a duplicate Content-Length or Host; a
// non-numeric Content-Length; a body shorter than Content-Length; any Transfer-Encoding.
std::optional<HttpRequest> parse_http_request(std::string_view raw);

// Percent-decoding with '+' as space. nullopt on '%' not followed by two hex digits.
std::optional<std::string> url_decode(std::string_view s);

// URL-decoded value of the first "name=" parameter; nullopt if absent or undecodable.
std::optional<std::string> query_param(std::string_view query, std::string_view name);

// Status line, Content-Type, Content-Length, Cache-Control: no-store,
// X-Content-Type-Options: nosniff, Connection: close, extra headers, body. No CORS headers.
std::string serialize_response(const HttpResponse& r);

} // namespace wsm::http
