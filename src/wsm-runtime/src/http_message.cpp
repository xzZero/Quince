#include "wsm/http_message.hpp"

#include <cctype>
#include <charconv>

namespace wsm::http {
namespace {

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

const char* reason_phrase(int status) {
    switch (status) {
    case 200: return "OK";
    case 202: return "Accepted";
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 413: return "Payload Too Large";
    case 415: return "Unsupported Media Type";
    case 429: return "Too Many Requests";
    case 500: return "Internal Server Error";
    case 503: return "Service Unavailable";
    case 504: return "Gateway Timeout";
    default: return "Unknown";
    }
}

} // namespace

std::string HttpRequest::header(std::string_view lower_name) const {
    auto it = headers.find(std::string(lower_name));
    return it == headers.end() ? std::string() : it->second;
}

std::optional<HttpRequest> parse_http_request(std::string_view raw) {
    const size_t head_end = raw.find("\r\n\r\n");
    if (head_end == std::string_view::npos) return std::nullopt;
    const std::string_view head = raw.substr(0, head_end);

    size_t line_end = head.find("\r\n");
    const std::string_view request_line = head.substr(0, line_end);
    std::string_view tokens[3];
    size_t count = 0, start = 0;
    for (;;) {
        const size_t sp = request_line.find(' ', start);
        const std::string_view token = request_line.substr(start, sp == std::string_view::npos ? sp : sp - start);
        if (token.empty() || count == 3) return std::nullopt;
        tokens[count++] = token;
        if (sp == std::string_view::npos) break;
        start = sp + 1;
    }
    if (count != 3 || (tokens[2] != "HTTP/1.1" && tokens[2] != "HTTP/1.0")) return std::nullopt;

    HttpRequest req;
    req.method = std::string(tokens[0]);
    const std::string_view target = tokens[1];
    const size_t q = target.find('?');
    req.path = std::string(target.substr(0, q));
    if (q != std::string_view::npos) req.query = std::string(target.substr(q + 1));

    while (line_end != std::string_view::npos) {
        const size_t next = head.find("\r\n", line_end + 2);
        const std::string_view line = head.substr(line_end + 2, next == std::string_view::npos ? next : next - line_end - 2);
        line_end = next;
        const size_t colon = line.find(':');
        if (colon == std::string_view::npos || colon == 0) return std::nullopt;
        const std::string name = lower(line.substr(0, colon));
        if (name.find_first_of(" \t") != std::string::npos) return std::nullopt;
        const bool exists = req.headers.count(name) != 0;
        if (exists && (name == "content-length" || name == "host")) return std::nullopt;
        if (!exists) req.headers.emplace(name, std::string(trim(line.substr(colon + 1))));
    }

    if (req.headers.count("transfer-encoding")) return std::nullopt;
    size_t length = 0;
    if (auto it = req.headers.find("content-length"); it != req.headers.end()) {
        const std::string& v = it->second;
        if (v.empty() || v.size() > 12) return std::nullopt;
        auto [end, ec] = std::from_chars(v.data(), v.data() + v.size(), length);
        if (ec != std::errc() || end != v.data() + v.size()) return std::nullopt;
    }
    const std::string_view rest = raw.substr(head_end + 4);
    if (rest.size() < length) return std::nullopt;
    req.body = std::string(rest.substr(0, length));
    return req;
}

std::optional<std::string> url_decode(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%') {
            if (i + 2 >= s.size()) return std::nullopt;
            const int hi = hex_value(s[i + 1]), lo = hex_value(s[i + 2]);
            if (hi < 0 || lo < 0) return std::nullopt;
            out.push_back(static_cast<char>(hi * 16 + lo));
            i += 2;
        } else {
            out.push_back(s[i] == '+' ? ' ' : s[i]);
        }
    }
    return out;
}

std::optional<std::string> query_param(std::string_view query, std::string_view name) {
    while (!query.empty()) {
        const size_t amp = query.find('&');
        const std::string_view pair = query.substr(0, amp);
        const size_t eq = pair.find('=');
        if (pair.substr(0, eq) == name) return url_decode(eq == std::string_view::npos ? std::string_view() : pair.substr(eq + 1));
        if (amp == std::string_view::npos) break;
        query.remove_prefix(amp + 1);
    }
    return std::nullopt;
}

std::string serialize_response(const HttpResponse& r) {
    std::string out = "HTTP/1.1 " + std::to_string(r.status) + " " + reason_phrase(r.status) + "\r\n";
    out += "Content-Type: " + r.content_type + "\r\n";
    out += "Content-Length: " + std::to_string(r.body.size()) + "\r\n";
    out += "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nConnection: close\r\n";
    for (const auto& [name, value] : r.headers) out += name + ": " + value + "\r\n";
    out += "\r\n";
    out += r.body;
    return out;
}

} // namespace wsm::http
